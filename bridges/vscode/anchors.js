'use strict';
// VS Code offsets and inserted strings both count UTF-16 code units.
function advance(anchor, version, changes) {
  if (anchor.state === 'unverified') return anchor;
  const frozen = {...anchor, state: 'unverified'};
  if (version !== anchor.version + 1 || !changes.length) return frozen;
  const ordered = [...changes].sort((a,b) => a.rangeOffset - b.rangeOffset);
  let delta = 0, previousEnd = -1, previousStart = -1;
  let state = anchor.state, gap, deletedRange;
  for (const {rangeOffset: a, rangeLength: n, text} of ordered) {
    const b = a + n;
    if (!Number.isSafeInteger(a) || !Number.isSafeInteger(n) || a < 0 || n < 0 ||
        a < previousEnd || a === previousStart || typeof text !== 'string') return frozen;
    previousStart = a;
    previousEnd = b;
    if (anchor.state === 'deleted') {
      if (b < anchor.start) delta += text.length - n;
      else if (a <= anchor.start) state = 'unverified';
    } else if (b <= anchor.start) delta += text.length - n;
    else if (a < anchor.end) {
      state = !text.length && a <= anchor.start && b >= anchor.end ? 'deleted' : 'unverified';
      if (state === 'deleted') {gap = a + delta;deletedRange = [a,b];}
    }
  }
  if (deletedRange && ordered.some(c=>c.text.length && c.rangeOffset <= deletedRange[1] &&
      c.rangeOffset+c.rangeLength >= deletedRange[0])) state='unverified';
  return {start:gap ?? anchor.start + delta, end:gap ?? anchor.end + delta, version, state};
}
function savedToken(id, start, end, snapshot) {
  return snapshot ? [id, start, end, snapshot].join(':') : id;
}
function savedRange(token, snapshot) {
  const parts = token.split(':');
  if (parts.length !== 4 || !snapshot || snapshot !== parts[3]) return;
  const start = Number(parts[1]), end = Number(parts[2]);
  if (Number.isSafeInteger(start) && Number.isSafeInteger(end) && start >= 0 && start < end)
    return {start, end};
}
function sameView(anchor, editor, visible) {
  return anchor.doc===editor.document && (anchor.editor===editor ||
    (anchor.column===editor.viewColumn && !visible.includes(anchor.editor)));
}
module.exports = {advance, savedToken, savedRange, sameView};
