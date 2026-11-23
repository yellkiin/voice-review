function matlab_live_fixture
% Invoked only in a newly started acceptance desktop.
folder=getenv('VOICE_FIXTURE_DIR');
logfile=fullfile(folder,'results.log');
try
    file=fullfile(folder,'voice_fixture.m');
    fid=fopen(file,'w');fprintf(fid,'%% same\n%% same\n%% last\n');fclose(fid);
    doc=matlab.desktop.editor.openDocument(file);
    voice_review_bridge();
    for row=[2 1 3]
        doc.Selection=[row 3 row 7];
        drawnow;pause(1);
        marker=fullfile(folder,sprintf('ready%d',row));
        fid=fopen(marker,'w');fprintf(fid,'%d',feature('getpid'));fclose(fid);
        for k=1:150
            pause(0.2);drawnow;
            if isfile(fullfile(folder,sprintf('done%d',row))),break;end
        end
        if k==150,error('Native probe did not acknowledge round %d',row);end
    end
    writelines("PASS MATLAB editor selections",logfile);
catch ex
    writelines(string(getReport(ex,'extended','hyperlinks','off')),logfile);
end
exit;
end
