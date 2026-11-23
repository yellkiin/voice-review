'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
test('duplicate text, boundaries, and overwritten originals', () => {
  const source = path.resolve(__dirname, '../../bridges/vscode/anchors.js');
  assert.ok(fs.existsSync(source), 'native ranges need edit tracking');
  const {advance} = require(source);
  const anchor = {start: 5, end: 8, version: 1, state: 'verified'};
  // "abc\r\nabc": the second occurrence is selected.
  const changed = (rangeOffset, rangeLength, text) => ({rangeOffset, rangeLength, text});
  const first = advance(anchor, 2, [changed(0, 0, '😀\r\n')]);
  assert.deepEqual(first, {start:9, end:12, version:2, state:'verified'});
  const second = advance(first, 3, [changed(12, 0, '!'), changed(9, 0, '?')]);
  assert.deepEqual(second, {start:10, end:13, version:3, state:'verified'});
  assert.equal(advance(second, 4, [changed(10, 3, 'abc')]).state, 'unverified');
  const deleted=advance(second,4,[changed(9,5,'')]);
  assert.equal(deleted.state,'deleted');
  assert.equal(advance(second,4,[changed(10,3,''),changed(13,0,'abc')]).state,'unverified');
  assert.equal(advance(deleted,5,[changed(9,0,'abc')]).state,'unverified','reinsertion at the deleted range must not revive identity');
  assert.equal(advance(second, 5, [changed(0, 0, 'a')]).state, 'unverified');
  assert.equal(advance(second, 4, [changed(0, 1, ''), changed(0, 2, '')]).state, 'unverified');
  assert.equal(advance(second, 4, [changed(11, 0, 'a')]).state, 'unverified');
});

test('saved highlight receipts keep the exact duplicate and reject a changed file snapshot', () => {
  const {savedToken, savedRange} = require('../../bridges/vscode/anchors');
  const snapshot = '1234-9a-5-7';
  const token = savedToken('vsc.epoch.id', 5, 9, snapshot);
  assert.deepEqual(savedRange(token, snapshot), {start: 5, end: 9});
  assert.equal(savedRange(token, '1234-9b-5-7'), undefined);
  assert.equal(savedRange(token, ''), undefined);
  assert.equal(savedRange('vsc.epoch.id', snapshot), undefined);
});
test('a hidden dirty tab can resume in its original editor group',()=>{
  const {sameView}=require('../../bridges/vscode/anchors');
  const document={}, before={document,viewColumn:1}, after={document,viewColumn:1};
  const anchor={editor:before,doc:document,column:1};
  assert.equal(sameView(anchor,after,[after]),true);
  assert.equal(sameView(anchor,after,[before,after]),false);
  assert.equal(sameView(anchor,{document,viewColumn:2},[]),false);
  assert.equal(sameView(anchor,{document:{},viewColumn:1},[]),false);
});
