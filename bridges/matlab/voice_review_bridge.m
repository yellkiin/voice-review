function voice_review_bridge(action)
% Run voice_review_bridge in the desktop whose docked .m editor you want
% to annotate. Run voice_review_bridge("stop") to remove the local endpoint.
arguments
    action (1,1) string = "start"
end
persistent active
if ~isempty(active) && isvalid(active)
    stop(active);
    delete(active);
end
active = [];
if action == "stop", return; end
if action ~= "start", error("Expected start or stop"); end
session = num2str(feature('getpid'));
name = ['VoiceReviewMatlab-' session];
try, NET.addAssembly('System.IO.Pipes'); catch, NET.addAssembly('System.Core'); end
pipe = [];
waiting = [];
reading = [];
reader = [];
deadline = [];
openPipe();
active = timer('ExecutionMode','fixedSpacing','Period',0.15, ...
    'BusyMode','drop','TimerFcn',@tick,'StopFcn',@shutdown);
start(active);

    function openPipe()
        closePipe();
        try
            % .NET's CurrentUserOnly rejects other users before accepting a client.
            flags = bitor(int32(System.IO.Pipes.PipeOptions.Asynchronous), ...
                int32(System.IO.Pipes.PipeOptions.CurrentUserOnly));
            options = System.Enum.ToObject(System.IO.Pipes.PipeOptions.Asynchronous.GetType(),flags);
            pipe = System.IO.Pipes.NamedPipeServerStream(name, ...
                System.IO.Pipes.PipeDirection.InOut,int32(1), ...
                System.IO.Pipes.PipeTransmissionMode.Byte,options,int32(4096),int32(65536));
        catch
            try, NET.addAssembly('System.IO.Pipes.AccessControl'); catch, NET.addAssembly('System.Core'); end
            access = System.IO.Pipes.PipeSecurity();
            identity = System.Security.Principal.WindowsIdentity.GetCurrent();
            rule = System.IO.Pipes.PipeAccessRule(identity.User, ...
                System.IO.Pipes.PipeAccessRights.FullControl, ...
                System.Security.AccessControl.AccessControlType.Allow);
            access.SetAccessRuleProtection(true,false);
            access.AddAccessRule(rule);
            pipe = System.IO.Pipes.NamedPipeServerStream(name, ...
            System.IO.Pipes.PipeDirection.InOut,int32(1), ...
            System.IO.Pipes.PipeTransmissionMode.Byte, ...
            System.IO.Pipes.PipeOptions.Asynchronous,int32(4096),int32(65536),access);
        end
        waiting = pipe.WaitForConnectionAsync();
    end
    function closePipe()
        if ~isempty(pipe), pipe.Dispose(); end
        pipe=[]; waiting=[]; reading=[]; reader=[]; deadline=[];
    end
    function shutdown(~,~)
        closePipe();
    end
    function tick(~,~)
        try
            if ~isempty(waiting)
                if ~waiting.IsCompleted, return; end
                waiting.GetAwaiter().GetResult();
                waiting=[];
                reader=System.IO.StreamReader(pipe,System.Text.Encoding.ASCII);
                reading=reader.ReadLineAsync();
                deadline=tic;
            end
            if ~reading.IsCompleted
                if toc(deadline)>2, openPipe(); end
                return
            end
            message=char(reading.Result);
            fields=strsplit(message,'|','CollapseDelimiters',false);
            reply='error';
            if numel(fields)==6 && strcmp(fields{1},'1') && any(strcmp(fields{2},{'capture','document','locate'})) ...
                    && strcmp(fields{3},session) && ~isempty(regexp(fields{4},'^[0-9a-f]{32}$','once'))
                doc=matlab.desktop.editor.getActive();
                if ~isempty(doc) && endsWith(doc.Filename,'.m','IgnoreCase',true) && isfile(doc.Filename)
                    values={};
                    if strcmp(fields{2},'document')
                        values={doc.Filename,'MATLAB','','',''};
                    elseif strcmp(fields{2},'locate')
                        target=regexp(fields{5},'^([0-9a-f]+)~([0-9a-f]{64})\.(\d+)\.(\d+)\.(\d+)\.(\d+)$','tokens','once');
                        if ~isempty(target) && ~doc.Modified
                            filename=native2unicode(uint8(sscanf(target{1},'%2x').'),'UTF-8');
                            if strcmpi(filename,doc.Filename) && strcmp(target{2},sourceDigest(doc))
                                range=str2double(target(3:6));
                                doc.makeActive();
                                doc.Selection=range;
                                if isequal(range,doc.Selection), values=selectedValues(doc,range,target{2}); end
                            end
                        end
                    elseif size(doc.ExtendedSelection,1)==1
                        range=doc.Selection;
                        digest='';
                        if ~doc.Modified && ~isempty(doc.SelectedText), digest=sourceDigest(doc); end
                        values=selectedValues(doc,range,digest);
                    end
                    if ~isempty(values) && isequal(doc,matlab.desktop.editor.getActive())
                        data=cellfun(@hexText,values,'UniformOutput',false);
                        reply=strjoin([{'1',fields{4}},data],'|');
                    end
                end
            end
            bytes=uint8([reply char(10)]);
            pipe.Write(bytes,int32(0),int32(numel(bytes)));
            pipe.Flush();
        catch
            % A busy desktop, stale connection or unsupported view has no ticket.
        end
        openPipe();
    end
end
function values=selectedValues(doc,range,digest)
values={};
selection=doc.SelectedText;
if isempty(selection) || ~isequal(range,doc.Selection), return; end
if numel(selection)>8192, selection=[selection(1:8192) '…']; end
token='';
if ~isempty(digest), token=[digest sprintf('.%d.%d.%d.%d',range)]; end
values={doc.Filename,'MATLAB',sprintf('%d,%d – %d,%d',range),selection,token};
end
function value=sourceDigest(doc)
hash=System.Security.Cryptography.SHA256.Create();
cleanup=onCleanup(@()hash.Dispose());
bytes=unicode2native(doc.Text,'UTF-8');
value=lower(reshape(dec2hex(uint8(hash.ComputeHash(uint8(bytes))),2).',1,[]));
end
function result=hexText(value)
if isempty(value), result='';return;end
result=lower(reshape(dec2hex(unicode2native(char(value),'UTF-8'),2).',1,[]));
end
