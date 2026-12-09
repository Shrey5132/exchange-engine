"""New and established clients stay responsive after resets during accept."""
import json
import test_server as t
t.configure()
results=[]
for trial in range(3):
 with t.server('accept_reset_fixed_'+str(trial)):
  anchor=t.Client()
  for iteration in range(100):
   aborted=t.Client();aborted.s.sendall(t.auth(1,999)[:7]);aborted.close(True)
   probe=t.Client()
   try:probe.expect(t.msg(255),t.msg(1))
   finally:probe.close()
   anchor.expect(t.msg(255),t.msg(1))
  anchor.close()
  results.append({'trial':trial+1,'resets':100,'new_client_checks':100,'existing_client_checks':100,'status':'passed'})
(t.OUTPUT/'results.json').write_text(json.dumps(results,indent=2)+'\n')
print(json.dumps(results),flush=True)
