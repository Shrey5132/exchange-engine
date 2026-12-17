"""Instrument a build-directory copy; production server.cpp stays untouched."""
from pathlib import Path
import sys

source = Path(sys.argv[1]).read_text()
changes = {
    'int main() {': 'int run_server() {',
    'void handle_msg(std::uint32_t session_idx, Message& msg) {':
        'void handle_msg(std::uint32_t session_idx, Message& msg) {\n    ::probe.begin(session_idx, msg, trade_seq);',
    '            if (ec)\n                std::cout << "announcement failed: "':
        '            ::probe.udp_sent(announce_buffers.front(), bool(ec));\n            if (ec)\n                std::cout << "announcement failed: "',
    '[session_idx](boost::system::error_code ec, std::uint32_t bytes) {':
        '[session_idx](boost::system::error_code ec, std::uint32_t bytes) {\n            ::probe.read_callback();',
    '    std::uint32_t count = s.write_buffers.size();':
        '    std::uint32_t count = s.write_buffers.size();\n    const auto probe_count = ::probe.tcp_batch(session_idx, s.write_buffers, count);',
    '[session_idx, count](boost::system::error_code ec, std::uint32_t) {':
        '[session_idx, count, probe_count](boost::system::error_code ec, std::uint32_t) {\n            ::probe.tcp_sent(probe_count, bool(ec));',

}
for old, new in changes.items():
    if source.count(old) != 1:
        raise RuntimeError(f'Instrumentation anchor changed: {old}')
    source = source.replace(old, new)
headers = [line for line in source.splitlines() if line.startswith('#include ')]
body = '\n'.join(line for line in source.splitlines() if not line.startswith('#include '))
Path(sys.argv[2]).write_text('\n'.join(headers) + '\nnamespace udp_server {\n' + body + '\n}\n')
