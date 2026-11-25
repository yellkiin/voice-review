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
      const scrollRows = ext === 'py' ? '\r\n' + Array.from({length:240},(_,i)=>'line '+i).join('\r\n') : '';
      await fs.writeFile(file,'same\r\nsame\r\nlast'+scrollRows,'utf8');
      const doc = await vscode.workspace.openTextDocument(file);
      let editor = await vscode.window.showTextDocument(doc,{preview:false});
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
      editor.selection = new vscode.Selection(0,0,0,0);
      assert.equal((await invoke(window,'document')).trim().toLowerCase(),file.toLowerCase());
      editor.selection = new vscode.Selection(1,0,1,4);
      const paint = async (...tokens) => Number((await invoke('--decorations', window, file, ...tokens)).trim());
      assert.equal(await paint(token),1,'creation must paint the original duplicate');
      assert.equal(await paint(),0,'deleting the last note clears its decoration');
      assert.equal(await paint(token),1,'restore paints again');
      if(ext==='py') {
        const epoch=/^vsc\.([0-9a-f]{32})\./.exec(token)[1];
        const marker=path.join(process.env.LOCALAPPDATA,'VoiceReview','CodeBridge',epoch);
        const handshake=await fs.readFile(marker);
        try {
          await fs.writeFile(marker,handshake.subarray(0,64));
          await assert.rejects(()=>invoke(window,'document'),/VS Code bridge unavailable/,
            'an older extension must take the normal upgrade path');
        } finally {
          await fs.writeFile(marker,handshake);
        }
        const inView=()=>editor.visibleRanges.some(view=>view.contains(editor.selection.start));
        const until=async(test,message)=>{
          for(let i=0;i<40 && !test();i++) await wait(25);
          assert.ok(test(),message);
        };
        await vscode.commands.executeCommand('editorScroll',{to:'down',by:'line',value:110,revealCursor:false});
        await until(()=>!inView(),'the editor must actually scroll the selection out of view');
        const bottom=editor.visibleRanges[0].start.line;
        await vscode.commands.executeCommand('editorScroll',{to:'up',by:'line',value:8,revealCursor:false});
        await until(()=>editor.visibleRanges[0].start.line<bottom,'reverse scroll must move the viewport');
        assert.ok(!inView());
        assert.equal(editor.selection.start.line,1,'scrolling leaves the second duplicate selected');
        assert.equal((await invoke(window,token)).trim(),'verified','a read-only check preserves the viewport');
        assert.ok(!inView());
        assert.equal((await invoke('--locate',window,file,token,'scroll')).trim(),'selected');
        await until(inView,'locating an already selected note must scroll it back into view');
        assert.equal(editor.selection.start.line,1);
        await log('PASS VS Code offscreen selection after forward and reverse scrolling');
        const split=await vscode.window.showTextDocument(doc,{viewColumn:vscode.ViewColumn.Beside,preview:false});
        assert.notEqual(split.viewColumn,editor.viewColumn);
        split.selection=new vscode.Selection(0,0,0,4);
        assert.equal(await paint(token),2,'both views paint the same document anchor');
        assert.equal((await invoke('--locate',window,file,token,'split')).trim(),'selected',
          'a painted note must reveal its exact range in the active split');
        assert.equal(split.selection.start.line,1);
        await vscode.commands.executeCommand('workbench.action.closeActiveEditor');
        editor=await vscode.window.showTextDocument(doc,{viewColumn:editor.viewColumn,preview:false});
        await log('PASS VS Code same document in two editor groups');
      }
      if(ext==='md') {
        assert.ok(await editor.edit(b=>b.insert(new vscode.Position(2,4),'!')));
        editor.selection=new vscode.Selection(1,1,1,4);
        const dirty=(await invoke(window)).split(/\r?\n/)[3];
        assert.equal(dirty.includes(':'),false,'dirty document uses live receipt');
        const column=editor.viewColumn;
        const side=await vscode.workspace.openTextDocument({language:'plaintext'});
        await vscode.window.showTextDocument(side,{preview:false,viewColumn:column});
        await assert.rejects(()=>invoke(window,'document'),'untitled tabs have no saved file identity');
        editor=await vscode.window.showTextDocument(doc,{preview:false,viewColumn:column});
        assert.equal((await invoke(window,'document')).trim().toLowerCase(),file.toLowerCase());
        assert.equal(await paint(dirty),1,'switching tabs keeps a dirty document anchor');
        assert.equal((await invoke('--locate',window,file,dirty,'dirty')).trim(),'selected');
      }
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
      assert.equal(await paint(token),0,'overwriting the source clears the marker');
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
      const current = vscode.window.activeTextEditor;
      current.selection = new vscode.Selection(0,0,0,2);
      const saved = (await invoke(window)).split(/\r?\n/)[3];
      assert.equal(await paint(saved),1);
      await vscode.commands.executeCommand('workbench.action.closeActiveEditor');
      await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(file));
      assert.equal(await paint(saved),1,'identical saved file restores a decoration after reopening');
      assert.equal((await invoke('--locate',window,file,saved,'reopen')).trim(),'selected');
      assert.equal(vscode.window.activeTextEditor.document.getText(vscode.window.activeTextEditor.selection),'😀');
      assert.equal(await paint(),0);
      await log('PASS '+ext+' capture, no-move verification, explicit candidate receipt, replacement and reopen refusal');
    }
    await log('PASS all VS Code fixtures');
  } catch(e) {await log('FAIL '+(e.stack||e));throw e;}
}
module.exports={run};
