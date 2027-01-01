"""Outline of the public C# gameplay SDK, read from its source, so it is never out of date."""

import re
from difflib import SequenceMatcher
from pathlib import Path

_TYPE = re.compile(r'^(?:public|protected)\s+(?:(?:static|sealed|abstract|partial|readonly|ref|unsafe|new)\s+)*(class|struct|interface|enum|record|delegate)\b')
_MAX_MATCHES = 40
_LONG_TYPE = 7000


def _summary(lines: list[str]) -> str:
    text = ' '.join(line.strip()[3:].strip() for line in lines)
    text = re.sub(r'<(?:param|typeparam|returns|exception)\b[^>]*>.*?</\w+>', '', text)
    text = re.sub(r'<(?:see|paramref|typeparamref)\b[^>]*?"(?:\w:)?([^"]*)"\s*/>', r'\1', text)
    text = re.sub(r'</?[a-zA-Z][^>]*>', '', text)
    return ' '.join(text.replace('&lt;', '<').replace('&gt;', '>').replace('&amp;', '&').split())


def _signature(lines: list[str], start: int) -> str:
    """The declaration that starts on a line, without its body."""
    text = ''
    for index in range(start, min(start + 20, len(lines))):
        text += ' ' + lines[index].split(' //')[0].strip()
        end = re.search(r'=>|\{|;', text)
        if end and text[:end.start()].count('(') == text[:end.start()].count(')'):
            break
    else:
        return text.strip()
    head = text[:end.start()].strip()
    if end.group() != '{' or '(' in head or re.search(r'\b(class|struct|interface|enum|record)\b', head):
        return head
    # A property: say whether a script can set it.
    indent = len(lines[start]) - len(lines[start].lstrip())
    body = text[end.start():]
    if '}' not in body:
        for line in lines[index + 1:]:
            body += '\n' + line
            if line.startswith(' ' * indent + '}'):
                break
    return head + (' { get; set; }' if re.search(r'(?<!private )(?<!internal )(?<!protected )\b(?:set|init)\b\s*(?:;|=>|\{|\n)', body) else ' { get; }')


def parse(source: str) -> dict:
    """Public types of one file: name -> declaration, summary and members."""
    lines = source.splitlines()
    types, stack, docs = {}, [], []
    for index, line in enumerate(lines):
        code = line.strip()
        indent = len(line) - len(line.lstrip())
        if code.startswith('///'):
            docs.append(code)
            continue
        if not code or code.startswith(('[', '//', '#')):
            continue
        while stack and indent <= stack[-1][0] and code[0] != '{':
            stack.pop()
        owner = stack[-1] if stack and indent == stack[-1][0] + 4 else None
        kind = _TYPE.match(code)
        if kind and (not stack or owner):
            declaration = _signature(lines, index)
            name = re.search(r'(\w+)\s*(?:<[^>(]*>)?\s*(?:\(|:|where|$)' if kind.group(1) == 'delegate' else kind.group(1) + r'\s+(?:struct\s+|class\s+)?(\w+)', declaration).group(1)
            name = (owner[1] + '.' if owner else '') + name
            # Partial types repeat.
            entry = types.setdefault(name, {'declaration': declaration, 'summary': '', 'members': []})
            entry['summary'] = entry['summary'] or _summary(docs)
            if kind.group(1) != 'delegate':
                stack.append((indent, name, kind.group(1)))
        elif owner and code[0] not in '{}':
            if owner[2] == 'enum':
                declaration = code.split(' //')[0].rstrip(', ')
            elif owner[2] == 'interface' or re.match(r'public\b|protected\b(?! internal (?:void|static) __)', code):
                declaration = _signature(lines, index)
            else:
                declaration = ''
            if declaration:
                summary = _summary(docs)
                types[owner[1]]['members'].append(declaration + ('  // ' + summary if summary else ''))
        elif not stack and not owner and re.match(r'(?:internal|private|file)\b.*\b(?:class|struct|interface|enum)\b', code):
            # Members of a type that scripts cannot see are not part of the API.
            stack.append((indent, '', 'hidden'))
            types.setdefault('', {'members': []})
        docs = []
    types.pop('', None)
    return types


def _load(sdk: Path) -> dict:
    types = {}
    for path in sorted(sdk.glob('*.cs')):
        for name, entry in parse(path.read_text(encoding='utf-8-sig')).items():
            known = types.setdefault(name, entry)
            if known is not entry:
                known['members'] += entry['members']
                known['summary'] = known['summary'] or entry['summary']
    return types


def hints(sdk: Path, text: str) -> dict:
    """For compiler errors about a member that is not there: the type's closest real ones."""
    missing = {match.groups() for match in re.finditer(r"CS(?:0117|1061): '(\w+)' does not contain a definition for '(\w+)'", text)}
    types = _load(sdk) if missing else {}
    found = {}
    for name, wanted in sorted(missing):
        members = types.get(name, {}).get('members', [])
        likeness = lambda member: max((SequenceMatcher(None, wanted.lower(), word.lower()).ratio() for word in re.findall(r'\w+', re.split(r'\(|\{|  //', member)[0])[-1:]), default=0)
        if members:
            found[f'{name}.{wanted}'] = sorted(members, key=likeness, reverse=True)[:5]
    return found


def lookup(sdk: Path, query: str = '') -> dict:
    types = _load(sdk)
    if not types:
        return {'error': f'no C# SDK source in {sdk}'}
    words = re.split(r'[\s.]+', query.strip().lower())
    if not query.strip():
        return {'result': {'types': {name: entry['summary'].split('. ')[0] for name, entry in types.items()}}}
    exact = [name for name in types if name.lower() == query.strip().lower()]
    if exact:
        name, entry = exact[0], types[exact[0]]
        if sum(map(len, entry['members'])) > _LONG_TYPE:
            entry = entry | {'members': [re.sub(r'(  // .*?\.)\s.*', r'\1', member) for member in entry['members']],
                             'note': f"Comments are cut to one sentence. For a member's full text, add its name: '{name} {{member}}'"}
        return {'result': {'type': name, **entry}}
    matches = []
    # A type whose own name holds the words comes before one that only mentions them.
    for name, entry in sorted(types.items(), key=lambda each: not all(word in each[0].lower() for word in words)):
        if all(word in (name + ' ' + entry['summary']).lower() for word in words):
            matches.append(f"{entry['declaration']}  // {entry['summary']}")
        matches += [f'{name}: {member}' for member in entry['members'] if all(word in f'{name} {member}'.lower() for word in words)]
    if not matches:
        return {'error': f"nothing in the script API matches '{query}'. Call script_api with no query for every type, or try one word"}
    return {'result': {'matches': matches[:_MAX_MATCHES], 'matched': len(matches)}}
