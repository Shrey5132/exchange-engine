import argparse, collections, concurrent.futures, contextlib, hashlib, json, pathlib, random, socket, struct, subprocess, sys, tempfile, time
ROOT=pathlib.Path(__file__).resolve().parent
SOURCE=ROOT.parent/'server.cpp'
BEFORE=hashlib.sha256(SOURCE.read_bytes()).hexdigest()
COUNTS=collections.Counter()
BINARY=None
OUTPUT=None

def configure():
 global BINARY, OUTPUT
 parser=argparse.ArgumentParser(description="Test the server over real localhost TCP connections.")
 parser.add_argument("server", type=pathlib.Path, help="Path to the built server executable")
 parser.add_argument("--output-dir", type=pathlib.Path, help="Directory for test logs and results")
 args=parser.parse_args()
 BINARY=args.server.resolve()
 if not BINARY.is_file():parser.error("Server executable does not exist: " + str(BINARY))
 OUTPUT=args.output_dir.resolve() if args.output_dir else pathlib.Path(tempfile.mkdtemp(prefix="exchange-engine-tests-"))
 OUTPUT.mkdir(parents=True, exist_ok=True)
 print("Test output:",OUTPUT,flush=True)


def msg(t,r=0,p=0,q=0): return struct.pack('<B3xIII',t,r,p,q)
def auth(t,u,p=0x11223344556677): return bytes([t])+p.to_bytes(7,'little')+u.to_bytes(8,'little')
def dep(t,n): return bytes([t])+bytes(7)+struct.pack('<Q',n)
class Client:
 def __init__(self):
  self.s=socket.create_connection(('127.0.0.1',9000),timeout=4);self.s.settimeout(4)
 def send(self,m): self.s.sendall(m);COUNTS['commands']+=len(m)//16
 def recv(self):
  b=b''
  while len(b)<16:
   x=self.s.recv(16-len(b));assert x,('unexpected EOF',b.hex());b+=x
  COUNTS['replies']+=1;return b
 def expect(self,m,expected):
  self.send(m);self.check(expected)
 def check(self,expected):
  actual=self.recv();assert actual==expected,('reply mismatch',actual.hex(),expected.hex())
 def close(self,rst=False):
  if rst:self.s.setsockopt(socket.SOL_SOCKET,socket.SO_LINGER,struct.pack('ii',1,0))
  self.s.close()
 def login(self,u):self.expect(auth(1,u),msg(0))
 def create(self,u,cash=0,shares=0):
  self.expect(auth(0,u),msg(0));self.login(u)
  if cash:self.expect(dep(4,cash),msg(0))
  if shares:self.expect(dep(5,shares),msg(0))

@contextlib.contextmanager
def server(name):
 # Refuse to send test requests to an unrelated server already using this port.
 with socket.socket() as probe:
  if probe.connect_ex(("127.0.0.1",9000))==0:
   raise RuntimeError("Port 9000 is in use; stop the existing server before testing")
 log=open(OUTPUT/(name+'.log'),'wb');p=subprocess.Popen([str(BINARY)],stdout=log,stderr=log)
 try:
  for _ in range(100):
   assert p.poll() is None,('server exited',p.returncode)
   try:c=Client();c.close();break
   except ConnectionRefusedError:time.sleep(.03)
  else:raise AssertionError('startup timeout')
  yield p
  assert p.poll() is None,('server crashed',p.returncode)
 finally:
  if p.poll() is not None:print('server exit before cleanup',name,p.returncode,flush=True)
  if p.poll() is None:p.terminate()
  p.wait(timeout=5);log.close()
  text=(OUTPUT/(name+'.log')).read_text()
  assert 'AddressSanitizer' not in text and 'runtime error:' not in text,text

def relogin(c,u):
 for _ in range(100):
  c.send(auth(1,u));r=c.recv()
  if r==msg(0):return
  assert r==msg(1);time.sleep(.01)
 raise AssertionError('account stayed locked after disconnect')

def auth_transport():
 with server('auth_transport'):
  a,b=Client(),Client()
  for t in (2,4,5,6,7):a.expect(msg(t),msg(1))
  a.expect(msg(8,42),msg(9,42));a.expect(msg(9,42),msg(11,42))
  a.expect(auth(1,101),msg(1));a.expect(auth(0,101),msg(0));b.expect(auth(0,101),msg(1))
  a.expect(auth(1,101,0x11223344556676),msg(1))
  frame=auth(1,101);a.s.sendall(frame[:5]);a.s.settimeout(.08)
  try:assert not a.s.recv(1),'response before complete frame';raise AssertionError('premature EOF')
  except socket.timeout:pass
  a.s.settimeout(4);a.s.sendall(frame[5:]);a.check(msg(0))
  a.expect(auth(1,101),msg(1));b.expect(auth(1,101),msg(1))
  a.send(msg(2)+auth(1,101)+dep(4,500)+dep(5,5));[a.check(msg(0)) for _ in range(4)]
  a.expect(dep(4,0),msg(1));a.expect(dep(5,0),msg(1));a.expect(msg(255),msg(1))
  a.expect(msg(2),msg(0));b.login(101);a.expect(msg(2),msg(1));b.expect(msg(2),msg(0))
  a.close();b.close()

def trading():
 with server('trading'):
  a,b,c=[Client() for _ in range(3)]
  for i,x in enumerate((a,b,c)):x.create(200+i,10000,100)
  a.expect(msg(7,11,100,3),msg(8,11,100,3));b.expect(msg(7,22,100,4),msg(8,22,100,4))
  c.send(msg(6,33,110,5));c.check(msg(5,33,100,3));c.check(msg(5,33,100,2));a.check(msg(6,11,100,3));b.check(msg(6,22,100,2))
  b.expect(msg(9,22),msg(12,22,100,2));b.expect(msg(9,22),msg(11,22));a.expect(msg(9,11),msg(11,11))
  c.expect(msg(6,34,90,3),msg(7,34,90,3));c.expect(msg(6,34,90,1),msg(1,34,90,1));b.expect(msg(8,34),msg(9,34))
  a.expect(msg(7,12,95,1),msg(8,12,95,1));c.expect(msg(8,34),msg(10,34,90,3));a.expect(msg(9,12),msg(12,12,95,1))
  # Incoming buy: partial legitimate fill then own order rejects remainder.
  c.expect(msg(7,40,80,1),msg(8,40,80,1));a.expect(msg(7,41,90,2),msg(8,41,90,2))
  a.send(msg(6,42,100,3));a.check(msg(5,42,80,1));a.check(msg(3,42,100,2));c.check(msg(6,40,80,1));a.expect(msg(9,41),msg(12,41,90,2))
  # Mirror for incoming sell.
  c.expect(msg(6,50,110,1),msg(7,50,110,1));a.expect(msg(6,51,100,2),msg(7,51,100,2))
  a.send(msg(7,52,90,3));a.check(msg(6,52,110,1));a.check(msg(4,52,90,2));c.check(msg(5,50,110,1));a.expect(msg(8,51),msg(10,51,100,2))
  # All list positions on both sides and boundary/reused slots.
  for side in (6,7):
   ack,ct,ok=(7,8,10) if side==6 else (8,9,12)
   for r in range(60,64):b.expect(msg(side,r,100,1),msg(ack,r,100,1))
   for r in (61,60,63,62):b.expect(msg(ct,r),msg(ok,r,100,1))
  for x in (a,b,c):x.close()

def disconnects():
 with server('disconnects'):
  a,b=Client(),Client();a.create(301,10000,10);b.create(302,10000,10)
  a.expect(msg(7,1,100,5),msg(8,1,100,5));a.close(True)
  # Synchronize account release via successful login then leave it offline.
  a=Client();relogin(a,301);a.expect(msg(2),msg(0))
  b.expect(msg(6,2,100,2),msg(5,2,100,2))
  a.login(301);a.expect(msg(9,1),msg(12,1,100,3))
  a.send(msg(3));assert a.s.recv(1)==b'';a.close();a=Client();relogin(a,301)
  a.expect(msg(7,3,100,11),msg(1,3,100,11)) # only 8 shares remain
  a.expect(msg(7,3,200,8),msg(8,3,200,8));a.expect(msg(9,3),msg(12,3,200,8))
  a.close();b.close()
  # More than the entire session pool over time; mixed abrupt and partial-frame closes.
  for i in range(1100):
   if i%100==0:print("disconnect churn",i,flush=True)
   c=Client();c.expect(msg(255),msg(1)) # ensure accept completed before this reset
   if i%3==0:c.s.sendall(auth(1,301)[:7]);c.close(True)
   else:
    relogin(c,301)
    if i%3==1:c.send(dep(4,1));c.close(True)
    else:c.send(msg(3));assert c.s.recv(1)==b'';c.close()
  c=Client();relogin(c,301);c.expect(msg(2),msg(0));c.close()

def concurrency():
 with server('concurrency'):
  n=16;sellers=[Client() for _ in range(n)];buyers=[Client() for _ in range(n)]
  for i,c in enumerate(sellers):c.create(400+i,0,1)
  for i,c in enumerate(buyers):c.create(500+i,100,0)
  with concurrent.futures.ThreadPoolExecutor(max_workers=n) as pool:
   list(pool.map(lambda pair:pair[1].expect(msg(7,1000+pair[0],100,1),msg(8,1000+pair[0],100,1)),enumerate(sellers)))
   list(pool.map(lambda pair:pair[1].expect(msg(6,2000+pair[0],100,1),msg(5,2000+pair[0],100,1)),enumerate(buyers)))
  for i,c in enumerate(sellers):c.check(msg(6,1000+i,100,1))
  for i,c in enumerate(buyers):c.expect(msg(8,2000+i),msg(9,2000+i))
  for c in sellers+buyers:c.close()

def random_model():
 with server('random_model'):
  rng=random.Random(82419);n=8;clients=[Client() for _ in range(n)]
  cash=[1000000]*n;shares=[1000]*n;book={};seq=0
  for i,c in enumerate(clients):c.create(600+i,cash[i],shares[i])
  def action(a,t,r,p=0,q=0):
   nonlocal seq
   m=msg(t,r,p,q);out=collections.defaultdict(list);key=(t,a,r)
   if t in (8,9):
    side=6 if t==8 else 7;k=(side,a,r);o=book.pop(k,None)
    if o is None:out[a].append(msg(9 if t==8 else 11,r,p,q))
    else:
     if side==6:cash[a]+=o['p']*o['q']
     else:shares[a]+=o['q']
     out[a].append(msg(10 if t==8 else 12,r,o['p'],o['q']))
   elif not 0<p<100000 or q==0 or (t==6 and cash[a]<p*q) or (t==7 and shares[a]<q) or key in book:
    out[a].append(msg(1,r,p,q))
   else:
    if t==6:cash[a]-=p*q
    else:shares[a]-=q
    remaining=q
    opposing=sorted([(k,o) for k,o in book.items() if k[0] != t and (o['p']<=p if t==6 else o['p']>=p)],key=lambda item:((item[1]['p'] if t==6 else -item[1]['p']),item[1]['seq']))
    for k,o in opposing:
     b=k[1]
     if a==b:
      if t==6:cash[a]+=p*remaining
      else:shares[a]+=remaining
      out[a].append(msg(3 if t==6 else 4,r,p,remaining));remaining=0;break
     filled=min(remaining,o['q']);remaining-=filled;o['q']-=filled;price=o['p']
     if t==6:
      cash[a]+=(p-price)*filled;shares[a]+=filled;cash[b]+=price*filled
     else:
      cash[a]+=price*filled;shares[b]+=filled
     out[a].append(msg(5 if t==6 else 6,r,price,filled));out[b].append(msg(6 if t==6 else 5,k[2],price,filled))
     if o['q']==0:del book[k]
     if remaining==0:break
    if remaining:
     seq+=1;book[key]={'p':p,'q':remaining,'seq':seq};out[a].append(msg(7 if t==6 else 8,r,p,remaining))
   clients[a].send(m)
   for client,replies in out.items():
    for reply in replies:clients[client].check(reply)
  for step in range(2500):
   a=rng.randrange(n);t=rng.choices([6,7,8,9],[35,35,15,15])[0];r=rng.randrange(1,100)
   p=rng.choice([0,1,63,64,90,99,100,101,110,4095,4096,99999,100000]);q=rng.choice([0,1,2,3,5,10,100000])
   action(a,t,r,p if t<8 else 0,q if t<8 else 0)
  for side,a,r in list(book):action(a,8 if side==6 else 9,r)
  assert not book
  # Probe exact spendable cash and inventory through admission, then cancel/refund.
  for a,c in enumerate(clients):
   action(a,6,5000,1,cash[a]+1)
   if cash[a]:action(a,6,5001,1,cash[a]);action(a,8,5001)
   action(a,7,5002,99999,shares[a]+1)
   if shares[a]:action(a,7,5003,99999,shares[a]);action(a,9,5003)
  assert sum(cash)==8000000 and sum(shares)==8000
  for c in clients:c.close()

def backpressure():
 with server('backpressure'):
  sellers=[Client() for _ in range(4)];buyer=Client();buyer.create(800,12000,0)
  for i,c in enumerate(sellers):
   c.create(810+i,0,30)
   for r in range(30):c.expect(msg(7,r+1,100,1),msg(8,r+1,100,1))
  buyer.send(msg(6,9000,100,120))
  # One match callback generates >100 responses: configured queue limit closes buyer.
  try:
   while buyer.s.recv(4096):pass
  except ConnectionResetError:pass
  buyer.close()
  for c in sellers:
   for r in range(30):c.check(msg(6,r+1,100,1))
  buyer=Client();relogin(buyer,800)
  buyer.expect(msg(6,9001,1,1),msg(1,9001,1,1))
  buyer.expect(msg(7,9002,100,120),msg(8,9002,100,120));buyer.expect(msg(9,9002),msg(12,9002,100,120))
  for c in sellers:c.close()
  buyer.close()

if __name__=='__main__':
 configure()
 results=[]
 for test in [auth_transport,trading,disconnects,concurrency,random_model,backpressure]:
  start=time.monotonic()
  try:
   test();row={'scenario':test.__name__,'status':'passed','seconds':round(time.monotonic()-start,2)}
  except Exception as e:
   import traceback
   traceback.print_exc();row={'scenario':test.__name__,'status':'failed','error':repr(e),'seconds':round(time.monotonic()-start,2)}
  results.append(row);print(json.dumps(row),flush=True)
 assert hashlib.sha256(SOURCE.read_bytes()).hexdigest()==BEFORE,'server source changed'
 result={'results':results,'counts':dict(COUNTS),'source_sha256':BEFORE,'source_unchanged':True}
 (OUTPUT/'results.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result),flush=True)

 if any(row["status"]!="passed" for row in results):sys.exit(1)
