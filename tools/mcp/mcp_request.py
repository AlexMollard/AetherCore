"""A JSON-RPC request as an MCP client writes it. Used by the tests and for checks by hand."""

META = {'io.modelcontextprotocol/protocolVersion': '2026-07-28', 'io.modelcontextprotocol/clientCapabilities': {}}


def request(method: str, msg_id: int | str = 1, **params) -> dict:
    return {'jsonrpc': '2.0', 'id': msg_id, 'method': method, 'params': {**params, '_meta': META}}


def call(name: str, arguments: dict | None = None, msg_id: int | str = 1) -> dict:
    return request('tools/call', msg_id, name=name, arguments=arguments or {})
