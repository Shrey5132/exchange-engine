"""Instrument a build-directory copy; production server.cpp stays untouched."""
from pathlib import Path
import sys

source = Path(sys.argv[1]).read_text()
changes = {
    'int main() {': 'int run_server() {',
    'void handle_msg(std::uint32_t session_idx, Message& msg) {':
        'void handle_msg(std::uint32_t session_idx, Message& msg) {\n    ::probe.begin(msg, trade_seq);',
    '            if (ec)\n                std::cout << "announcement failed: "':
        '            ::probe.sent(announce_buffers.front(), bool(ec));\n            if (ec)\n                std::cout << "announcement failed: "',
}
for old, new in changes.items():
    if source.count(old) != 1:
        raise RuntimeError(f'Instrumentation anchor changed: {old}')
    source = source.replace(old, new)
headers = [line for line in source.splitlines() if line.startswith('#include ')]
body = '\n'.join(line for line in source.splitlines() if not line.startswith('#include '))
Path(sys.argv[2]).write_text('\n'.join(headers) + '\nnamespace udp_server {\n' + body + '\n}\n')
