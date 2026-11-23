'use strict';
const vscode = require('vscode');
const fs = require('node:fs/promises');
const path = require('node:path');
const cp = require('node:child_process');
const assert = require('node:assert/strict');
const runProbe = require('node:util').promisify(cp.execFile);
const wait = ms => new Promise(r=>setTimeout(r,ms));
async function run() {
  const {VOICE_FIXTURE_DIR: dir, VOICE_PROBE: probe} = process.env;
  const invoke = async(...args) => (await runProbe(probe,args,{timeout:15000,windowsHide:true})).stdout;
  const log = line=>fs.appendFile(path.join(dir,'results.log'),line+'\n');
  try {
    await vscode.extensions.getExtension('voice-review-local.voice-review-selection').activate();
    for (const ext of ['py','cpp','h','md','c','cc','cxx','hpp','txt','m']) {
      const name = path.basename(dir)+'-fixture.'+ext;
      const file = path.join(dir,name);
      await fs.writeFile(file,'same\r\nsame\r\nlast','utf8');
      const doc = await vscode.workspace.openTextDocument(file);
      const editor = await vscode.window.showTextDocument(doc,{preview:false});
      editor.selection = new vscode.Selection(1,0,1,4);
      let window, response, error;
      for(let retry=0;retry<8;retry++) {
        await wait(400);
        try {
          window = (await invoke('--window',name)).trim();
          response = await invoke(window);
          break;
        } catch(e) {error=e;}
      }
      if(!response) throw error;
      const [actualFile, host, location, token, quote] = response.split(/\r?\n/);
      assert.equal(actualFile.toLowerCase(),file.toLowerCase());
      assert.equal(host,'VS Code');assert.equal(location,'2,1 – 2,5');assert.equal(quote,'same');
      assert.equal((await invoke(window,token,'state')).trim(),'verified');
      assert.ok(await editor.edit(b => b.insert(new vscode.Position(0,0),'😀\r\n')));
      editor.selection = new vscode.Selection(0,0,0,0);
      assert.equal((await invoke(window,token)).trim(),'unverified','verified check must leave a different selection untouched');
      assert.equal(editor.selection.start.line,0);
      assert.equal((await invoke(window,token,'candidate')).trim(),'candidate');
      await wait(100);
      assert.equal((await invoke(window,token)).trim(),'verified');
      await wait(100);
      assert.equal(editor.selection.start.line,2);
      assert.equal(doc.getText(editor.selection),'same');
      assert.ok(await editor.edit(b => b.replace(editor.selection,'other')));
      assert.equal((await invoke(window,token)).trim(),'unverified');
      assert.equal((await invoke(window,token,'state')).trim(),'unverified');
      editor.selection=new vscode.Selection(1,0,1,4);
      const deleted=(await invoke(window)).split(/\r?\n/)[3];
      assert.ok(await editor.edit(b=>b.delete(editor.selection)));
      assert.equal((await invoke(window,deleted,'state')).trim(),'deleted');
      assert.ok(await editor.edit(b=>b.insert(new vscode.Position(1,0),'same')));
      assert.equal((await invoke(window,deleted,'state')).trim(),'unverified');
      await doc.save();
      await vscode.commands.executeCommand('workbench.action.closeActiveEditor');
      await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(file));
      assert.equal((await invoke(window,token)).trim(),'unverified');
      assert.equal((await invoke(window,deleted,'state')).trim(),'unverified');
      await log('PASS '+ext+' capture, no-move verification, explicit candidate receipt, replacement and reopen refusal');
    }
    await log('PASS all VS Code fixtures');
  } catch(e) {await log('FAIL '+(e.stack||e));throw e;}
}
module.exports={run};
