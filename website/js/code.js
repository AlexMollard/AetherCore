'use strict';
// shortcut: patterns cover the C#, Rust, Slang and shell used on this site, use a real highlighter if that grows.
const shell = /(?<str>'[^']*'|"[^"]*"|https?:\S+)|(?<key>(?<=\s)--?[a-z][\w-]*)|(?<fn>^[\w./-]+)|(?<type>\b[a-z]+\.[a-z]+\b)/gm;
const source = new RegExp([
  String.raw`(?<note>\/\/.*)`,
  String.raw`(?<str>"(?:\\.|[^"\\])*")`,
  String.raw`(?<num>\b\d[\d.]*[fu]?\b)`,
  String.raw`(?<key>\b(?:public|sealed|class|override|void|float|int|string|const|return|null|new|if|pub|struct|impl|for|fn|mut|self|Self|i64)\b)`,
  String.raw`(?<type>(?<=\b(?:new|class|struct|for) |\[|[:>] )[A-Z]\w*|(?<![.\w])[A-Z]\w*(?=\.|<| [A-Za-z]))`,
  String.raw`(?<fn>\b[A-Za-z_]\w*(?=\(|!))`
].join('|'), 'g');

for (const code of document.querySelectorAll('pre > code')) {
  const text = code.textContent;
  const fields = new Set([...text.matchAll(/\w +([A-Z]\w*) *[;=]/g)].map(match => match[1]));
  const parts = [];
  let end = 0;
  for (const match of text.matchAll(code.classList.contains('shell') ? shell : source)) {
    const kind = Object.keys(match.groups).find(name => match.groups[name] !== undefined);
    if (kind === 'type' && fields.has(match[0])) continue;
    const span = document.createElement('span');
    span.className = `code-${kind}`;
    span.textContent = match[0];
    parts.push(text.slice(end, match.index), span);
    end = match.index + match[0].length;
  }
  code.replaceChildren(...parts, text.slice(end));
}
