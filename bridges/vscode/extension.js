'use strict';
const vscode = require('vscode');
const net = require('node:net');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const {advance} = require('./anchors');
const allowed = /\.(?:c|cpp|cc|cxx|h|hh|hpp|hxx|py|md|markdown|txt|m)$/i;
const hex = s => Buffer.from(s, 'utf8').toString('hex');
function activate(context) {
  const epoch = crypto.randomUUID().replace(/-/g, '');
  const anchors = new Map();
  const secret = crypto.randomBytes(32).toString('hex');
  const dir = path.join(process.env.LOCALAPPDATA,'VoiceReview','CodeBridge');
  fs.mkdirSync(dir,{recursive:true});
  const secretFile = path.join(dir,epoch);
  fs.writeFileSync(secretFile,secret,{flag:'wx',mode:0o600});
  const marker = vscode.window.createStatusBarItem('voiceReviewWindow', vscode.StatusBarAlignment.Left, 1);
  marker.name = '语音批注';
  marker.text = '$(mic)';
  marker.tooltip = '本机语音批注已连接';
  marker.accessibilityInformation = {label: 'VoiceReview ' + epoch};
  marker.show();
  async function request(command, token) {
    const editor = vscode.window.activeTextEditor;
    const input = vscode.window.tabGroups.activeTabGroup.activeTab?.input;
    if (!editor || !(input instanceof vscode.TabInputText) ||
        input.uri.toString() !== editor.document.uri.toString()) throw Error('text view required');
    const doc = editor.document;
    if (doc.uri.scheme !== 'file' || !allowed.test(doc.uri.fsPath) || doc.isClosed) throw Error('local file required');
    if (command === 'capture') {
      const sel = editor.selection;
      if (sel.isEmpty || editor.selections.length !== 1) throw Error('single selection required');
      const start = doc.offsetAt(sel.start), end = doc.offsetAt(sel.end);
      const previewEnd = doc.positionAt(Math.min(end, start + 8192));
      const quote = doc.getText(new vscode.Range(sel.start, previewEnd)) + (end-start>8192 ? '…' : '');
      const where = (p => (p.line+1)+','+(p.character+1));
      const location = where(sel.start)+' – '+where(sel.end);
      // Repeated reads of one unchanged selection share its original identity.
      for (const [id, a] of anchors) {
        if (a.editor === editor && a.version === doc.version && a.state === 'verified' &&
            a.start === start && a.end === end) return [doc.uri.fsPath,'VS Code',location,quote,id];
      }
      const id = 'vsc.'+epoch+'.'+crypto.randomUUID();
      if (anchors.size >= 4096) anchors.delete(anchors.keys().next().value);
      anchors.set(id, {editor, doc, version:doc.version, start, end, state:'verified'});
      return [doc.uri.fsPath,'VS Code',location,quote,id];
    }
    const a = anchors.get(token);
    if (!a || a.editor !== editor || a.doc !== doc || a.version !== doc.version) throw Error('unverified');
    if (command === 'state') return ['','VS Code',a.state,'',token];
    if (!['verify','candidate'].includes(command) || a.state !== 'verified') throw Error('unverified');
    const sel = new vscode.Selection(doc.positionAt(a.start),doc.positionAt(a.end));
    const same = () => vscode.window.activeTextEditor === editor && a.doc === editor.document &&
      a.state === 'verified' && a.version === doc.version && editor.selections.length === 1 &&
      editor.selection.start.isEqual(sel.start) && editor.selection.end.isEqual(sel.end);
    if (command === 'verify') {
      if (!same()) throw Error('different selection');
      return ['','VS Code','verified','',token];
    }
    if (!same()) {
      await new Promise((resolve,reject) => {
        const subscription = vscode.window.onDidChangeTextEditorSelection(e => {
          if (e.textEditor !== editor || !same()) return;
          clearTimeout(timer);subscription.dispose();resolve();
        });
        const timer=setTimeout(() => {subscription.dispose();reject(Error('no receipt'));},850);
        editor.selection = sel;
        editor.revealRange(sel,vscode.TextEditorRevealType.InCenterIfOutsideViewport);
      });
    }
    if (!same()) throw Error('selection changed');
    return ['','VS Code','candidate','',token];
  }
  const server = net.createServer(socket => {
    let message = '';
    socket.setTimeout(1200, () => socket.destroy());
    socket.on('error', () => {});
    socket.on('data', async chunk => {
      message += chunk.toString('ascii');
      if (message.length > 512) return socket.destroy();
      if (!message.includes('\n')) return;
      socket.pause();
      const [version, command, suppliedEpoch, id, token, suppliedSecret] = message.trimEnd().split('|');
      if (version !== '1' || suppliedEpoch !== epoch || suppliedSecret !== secret ||
          !/^[0-9a-f]{32}$/i.test(id)) return socket.destroy();
      try { socket.end(['1', id, ...(await request(command, token||'')).map(hex)].join('|')+'\n'); }
      catch { socket.end('error\n'); }
    });
  });
  server.on('error', () => marker.hide());
  server.listen('\\\\.\\pipe\\VoiceReviewCode-'+epoch);
  context.subscriptions.push(marker, {dispose:() => {server.close();fs.rmSync(secretFile,{force:true});}},
    vscode.workspace.onDidChangeTextDocument(e => {
      for (const a of anchors.values()) {
        if (a.doc === e.document && e.contentChanges.length) Object.assign(a, advance(a,e.document.version,e.contentChanges));
      }
    }),
    vscode.window.onDidChangeVisibleTextEditors(editors => {
      for (const [id,a] of anchors) if (!editors.includes(a.editor)) anchors.delete(id);
    }),
    vscode.workspace.onDidCloseTextDocument(doc => {
      for (const [id,a] of anchors) if (a.doc === doc) anchors.delete(id);
    }));
}
module.exports = {activate};
