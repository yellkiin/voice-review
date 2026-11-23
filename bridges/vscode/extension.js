'use strict';
const vscode = require('vscode');
const net = require('node:net');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const {advance, savedToken, savedRange, sameView} = require('./anchors');
const allowed = /\.(?:c|cpp|cc|cxx|h|hh|hpp|hxx|py|md|markdown|txt|m)$/i;
const hex = s => Buffer.from(s, 'utf8').toString('hex');
function activate(context) {
  const epoch = crypto.randomUUID().replace(/-/g, '');
  const anchors = new Map();
  const snapshots = new WeakMap();
  const restored = new WeakMap();
  const highlights = vscode.window.createTextEditorDecorationType({
    light: {backgroundColor: 'rgba(244,175,43,0.30)', borderColor: '#a46906'},
    dark: {backgroundColor: 'rgba(246,187,60,0.25)', borderColor: '#d7a840'},
    borderWidth: '0 0 1px 0', borderStyle: 'solid',
    overviewRulerColor: '#d9a63c', overviewRulerLane: vscode.OverviewRulerLane.Right,
    rangeBehavior: vscode.DecorationRangeBehavior.ClosedClosed
  });
  let highlightedPath = '', highlightedTokens = [];
  function snapshot(doc) {
    if (doc.isDirty || doc.uri.scheme !== 'file') return '';
    let stat;
    try { stat = fs.statSync(doc.uri.fsPath, {bigint:true}); } catch { return ''; }
    const stamp = [stat.dev, stat.ino, stat.mtimeNs, stat.size].map(v=>v.toString(16)).join('-');
    let previous = snapshots.get(doc);
    if (!previous || previous.version !== doc.version || previous.stamp !== stamp) {
      const hash = crypto.createHash('sha256').update(doc.getText(),'utf16le').digest('hex');
      previous = {version: doc.version, stamp, signature: stamp+'-'+hash};
      snapshots.set(doc, previous);
    }
    return previous.signature;
  }
  function resolve(doc,token,signature) {
    let a=anchors.get(token);
    if (!a || a.doc!==doc) {
      if (!restored.has(doc)) restored.set(doc, new Map());
      const saved=restored.get(doc);
      if (!saved.has(token)) {
        const original=savedRange(token,signature());
        if (original) saved.set(token,{...original,doc,version:doc.version,state:'verified'});
      }
      a=saved.get(token);
    }
    if (a?.version===doc.version && a.state==='verified') return a;
  }
  function decorate() {
    let count = 0;
    for (const editor of vscode.window.visibleTextEditors) {
      const doc = editor.document, ranges = [];
      if (doc.uri.scheme === 'file' && doc.uri.fsPath.toLowerCase() === highlightedPath) {
        let signature;
        for (const token of highlightedTokens) {
          const range = resolve(doc,token,()=>signature??=snapshot(doc));
          if (range) ranges.push(new vscode.Range(doc.positionAt(range.start), doc.positionAt(range.end)));
        }
      }
      editor.setDecorations(highlights, ranges);
      count += ranges.length;
    }
    return count;
  }
  const secret = crypto.randomBytes(32).toString('hex');
  const dir = path.join(process.env.LOCALAPPDATA,'VoiceReview','CodeBridge');
  fs.mkdirSync(dir,{recursive:true});
  const secretFile = path.join(dir,epoch);
  fs.writeFileSync(secretFile,secret,{flag:'wx',mode:0o600});
  const marker = vscode.window.createStatusBarItem('voiceReviewWindow', vscode.StatusBarAlignment.Left, 1);
  marker.name = '语音批注';
  marker.text = '$(mic)';
  marker.tooltip = '本机语音批注已连接';
  marker.accessibilityInformation = {label: 'VoiceReview 1.1 ' + epoch};
  marker.show();
  async function request(command, token) {
    if (command === 'highlights') {
      const [fileHex, ...tokens] = token.split('~');
      highlightedPath = fileHex ? path.normalize(Buffer.from(fileHex, 'hex').toString('utf8')).toLowerCase() : '';
      highlightedTokens = [...new Set(tokens)];
      return ['', 'VS Code', String(decorate()), '', ''];
    }
    const editor = vscode.window.activeTextEditor;
    const input = vscode.window.tabGroups.activeTabGroup.activeTab?.input;
    if (!editor || !(input instanceof vscode.TabInputText) ||
        input.uri.toString() !== editor.document.uri.toString()) throw Error('text view required');
    const doc = editor.document;
    if (doc.uri.scheme !== 'file' || doc.isClosed) throw Error('local file required');
    if (command === 'document') return [doc.uri.fsPath, 'VS Code', '', '', ''];
    if (!allowed.test(doc.uri.fsPath)) throw Error('unsupported selection');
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
        if (sameView(a,editor,vscode.window.visibleTextEditors) && a.version === doc.version && a.state === 'verified' &&
            a.start === start && a.end === end) return [doc.uri.fsPath,'VS Code',location,quote,id];
      }
      const id = savedToken('vsc.'+epoch+'.'+crypto.randomUUID(),start,end,snapshot(doc));
      if (anchors.size >= 4096) anchors.delete(anchors.keys().next().value);
      anchors.set(id, {editor, column:editor.viewColumn, doc, version:doc.version, start, end, state:'verified'});
      return [doc.uri.fsPath,'VS Code',location,quote,id];
    }
    let a;
    if (command === 'locate') {
      const [fileHex,target] = token.split('~');
      const file = path.normalize(Buffer.from(fileHex, 'hex').toString('utf8'));
      if (doc.uri.fsPath.toLowerCase() !== file.toLowerCase()) throw Error('different file');
      token=target;
      a=resolve(doc,token,()=>snapshot(doc));
      if(a?.editor && !sameView(a,editor,vscode.window.visibleTextEditors)) throw Error('different editor');
      command='candidate';
    } else {
      a=anchors.get(token);
      if(!a || !sameView(a,editor,vscode.window.visibleTextEditors)) throw Error('different editor');
    }
    if (!a || a.doc !== doc || a.version !== doc.version) throw Error('unverified');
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
      if (message.length > 8 * 1024 * 1024) return socket.destroy();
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
  context.subscriptions.push(marker, highlights, {dispose:() => {server.close();fs.rmSync(secretFile,{force:true});}},
    vscode.workspace.onDidChangeTextDocument(e => {
      for (const a of anchors.values()) {
        if (a.doc === e.document && e.contentChanges.length) Object.assign(a, advance(a,e.document.version,e.contentChanges));
      }
      if (e.contentChanges.length) for (const a of restored.get(e.document)?.values() || [])
        Object.assign(a,advance(a,e.document.version,e.contentChanges));
      if (highlightedTokens.length) decorate();
    }),
    vscode.window.onDidChangeVisibleTextEditors(editors => {
      for (const a of anchors.values()) {
        const current=editors.find(e=>sameView(a,e,editors));
        if(current) {a.editor=current;a.column=current.viewColumn;}
      }
      if (highlightedTokens.length) decorate();
    }),
    vscode.workspace.onDidCloseTextDocument(doc => {
      for (const [id,a] of anchors) if (a.doc === doc) anchors.delete(id);
    }));
}
module.exports = {activate};
