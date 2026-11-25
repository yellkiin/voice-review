function matlab_live_fixture
% Invoked only in a newly started acceptance desktop.
folder=getenv('VOICE_FIXTURE_DIR');
logfile=fullfile(folder,'results.log');
try
    file=fullfile(folder,'voice_fixture.m');
    fid=fopen(file,'w');fprintf(fid,'%% same\n%% same\n%% last\n');
    for line=4:230
        if ismember(line,[18 200]), fprintf(fid,'%% The selected part of this MATLAB comment is unique on screen.\n');
        else, fprintf(fid,'x = %d; %% line %03d\n',line,line); end
    end
    fclose(fid);
    doc=matlab.desktop.editor.openDocument(file);
    voice_review_bridge();
    for row=[0 2 1 3 18 200 90 4]
        if row==1, doc.close(); doc=matlab.desktop.editor.openDocument(file); end
        if row==0, doc.Selection=[1 1 1 1];
        elseif ismember(row,[18 200 90])
            doc.makeActive(); doc.goToLine(row);
            if row==90, doc.Selection=[90 1 90 2];
            else, doc.Selection=[row 3 row 39]; end
        elseif row==4
            doc.Text=[doc.Text newline '% changed']; doc.save(); doc.Selection=[1 1 1 1];
        else, doc.Selection=[row 3 row 7]; end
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
