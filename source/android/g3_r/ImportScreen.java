package com.tew1.recomp.tew1;

import android.app.AlertDialog;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.SystemClock;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.util.*;

/** SAF grants are needed only for the current selection. Re-select to resume at file boundaries. */
final class ImportScreen implements GameImport.Progress, GameImport.Verified {
    static final int FULL = 4005, RUNTIME = 4006, ADD_FOLDER = 4007;
    private final MainActivity a;
    private final SharedPreferences receipts;
    private GameImport catalog;
    private volatile boolean stopped;
    private AlertDialog dialog;
    private TextView message;
    private ProgressBar bar;
    private long last;
    private static final String LIB = "libtew1_game.so";
    private static final String LIB_SHA = "2ffee4943de4e71fa0fd2e626f9e8e0b61c3c2d585ba4902f097c5b695501021";
    private static final long LIB_BYTES = 117553912L;

    ImportScreen(MainActivity activity) {
        a=activity;
        receipts=a.getSharedPreferences("verified_imports",0);
        try {
            catalog=new GameImport(a.getAssets().open("gog-files.tsv"));
            if (catalog.items.size()!=274 || !Probe.SHA.equals(catalog.items.get("evilwithin.exe").sha))
                catalog=null;
        } catch (Exception badCatalog) { catalog=null; }
    }
    private String t(String zh,String en) { return a.t(zh,en); }
    private boolean active() { return !a.isDestroyed() && !a.isFinishing(); }
    private int dp(int v) { return Math.round(v * a.getResources().getDisplayMetrics().density); }
    private AlertDialog.Builder prompt() {
        return new AlertDialog.Builder(a) {
            @Override public AlertDialog show() {
                AlertDialog box=super.show();
                GradientDrawable bg=new GradientDrawable();
                bg.setColor(0xff1a1214);
                bg.setStroke(dp(1),0xff733437);
                bg.setCornerRadius(dp(10));
                box.getWindow().setBackgroundDrawable(bg);
                int screen=a.getResources().getDisplayMetrics().widthPixels;
                box.getWindow().setLayout(Math.min(dp(570),screen-dp(34)),WindowManager.LayoutParams.WRAP_CONTENT);
                for (int which:new int[]{AlertDialog.BUTTON_POSITIVE,AlertDialog.BUTTON_NEUTRAL,AlertDialog.BUTTON_NEGATIVE}) {
                    android.widget.Button btn=box.getButton(which);
                    if (btn==null) continue;
                    btn.setAllCaps(false);
                    btn.setTextColor(which==AlertDialog.BUTTON_NEGATIVE ? 0xffbaaaa8 : 0xffedbd82);
                    btn.setTextSize(14);
                }
                return box;
            }
        };
    }
    boolean standalone() { return a.getPackageName().equals("com.tew1.recomp.launcher"); }
    private File game() {
        File ext=a.getExternalFilesDir(null);
        return ext==null ? null : new File(ext,"game");
    }
    private File libDir() { return new File(a.getFilesDir(),"runtime"); }
    private File lib() { return new File(libDir(),LIB); }
    boolean hasLibrary() { return !standalone() || MobileAot.present(a) || (lib().isFile() && lib().length()==LIB_BYTES); }
    private String stamp(GameImport.Item item, File file) { return item.sha + ":" + file.lastModified(); }
    public boolean matches(GameImport.Item item, File file) {
        return file.lastModified()>0 && stamp(item,file).equals(receipts.getString(item.path,""));
    }
    public void store(GameImport.Item item, File file) {
        receipts.edit().putString(item.path,stamp(item,file)).apply();
    }
    private String status(GameImport.Status s) {
        String gameStatus = s.found==0 ? t("尚未导入游戏", "Game files missing") :
            (!s.baseReady() ? t("本体缺 "+s.missing[0]+" 个文件","Base missing "+s.missing[0]+" files")
                : t("已检测到本体","Base detected"));
        return gameStatus+"  ·  DLC "+s.dlcCount()+"/3";
    }
    String summary() {
        if (catalog==null) return t("文件清单读取失败","Cannot read file catalog");
        return status(catalog.status(game())) + (standalone() ?
            (hasLibrary() ? t("  ·  已有运行库","  ·  Runtime present") : auto() ? t("  ·  首次自动编译","  ·  Builds locally") : t("  ·  需运行库","  ·  Runtime needed")) : "");
    }
    private String dlc(GameImport.Status s) {
        StringBuilder b = new StringBuilder();
        for (int i=1;i<=3;i++) {
            b.append("\n").append(s.missing[i]==0 ? "✓ " : "– ").append(GameImport.DLC[i-1]);
            if (s.missing[i]!=0) b.append(t("  缺 "+s.missing[i]+" 项","  missing "+s.missing[i]));
        }
        return b.toString();
    }
    private void info(String title,String text) {
        if (!active()) return;
        prompt().setTitle(title).setMessage(text)
                .setPositiveButton(t("知道了","OK"),null).show();
    }
    void select() {
        if (catalog==null) { info("GOG",summary()); return; }
        GameImport.Status s=catalog.status(game());
        String text=t("1. 选下方版本，再选择已安装的 GOG 游戏根目录。\n"+
                      "2. 确认含 EvilWithin.exe、base、virtualtextures，点「使用此文件夹」。\n"+
                      "3. 核对空间并保持前台。重选目录可续传，选完整版可补齐 DLC。",
                      "1. Choose an edition and select your installed GOG folder.\n"+
                      "2. Look for EvilWithin.exe, base and virtualtextures. Tap Use this folder.\n"+
                      "3. Check storage and keep the app open. Re-select to resume or add DLC.");
        LinearLayout guide=new LinearLayout(a);
        guide.setOrientation(LinearLayout.VERTICAL);
        guide.setPadding(dp(24),dp(6),dp(24),dp(6));
        TextView steps=new TextView(a);
        steps.setText(text+(needsBuild()?"\n\n"+buildNote():""));
        steps.setTextColor(0xfff0e8e0);
        steps.setTextSize(14);
        steps.setLineSpacing(dp(3),1);
        guide.addView(steps);
        TextView packs=new TextView(a);
        packs.setText(status(s)+dlc(s));
        packs.setTextSize(13);
        packs.setTextColor(0xffd2af89);
        packs.setPadding(0,dp(9),0,0);
        guide.addView(packs);
        android.widget.ScrollView scroll=new android.widget.ScrollView(a);
        scroll.addView(guide);
        prompt().setTitle(t("导入 GOG 游戏目录","Import GOG folder")).setView(scroll)
                .setNegativeButton(t("取消","Cancel"),null)
                .setNeutralButton(t("仅本体 · 40G","Base · 40G"),(d,w)->a.launchImportTree(MainActivity.REQ_IMPORT_TREE))
                .setPositiveButton(t("本体 + 3 DLC · 59G","Full · 59G"),(d,w)->a.launchImportTree(FULL)).show();
    }
    void extras() {
        List<String> labels=new ArrayList<>();
        labels.add(t("补充目录 · 选择 base 或 virtualtextures","Add a base or virtualtextures folder"));
        labels.add(t("补充文件 · 可多选","Add individual files"));
        labels.add(t("检查已导入内容 · SHA-256","Verify installed files · SHA-256"));
        if (standalone()) labels.add(t("导入本地 ARM64 运行库","Import local ARM64 runtime"));
        prompt().setTitle(t("补充与检查","Add or verify")).setItems(labels.toArray(new String[0]),(d,w)->{
            if (w==0) a.launchImportTree(ADD_FOLDER);
            if (w==1) a.launchImportFiles();
            if (w==2) verify();
            if (w==3) selectLibrary();
        }).setNegativeButton(t("取消","Cancel"),null).show();
    }
    void selectLibrary() {
        prompt().setTitle(t("导入本地运行库","Import local runtime"))
            .setMessage(t("独立启动器不含游戏代码。请选择自己在本地生成、与 dev.15/16 匹配的 ARM64 文件 libtew1_game.so。它不同于 PC 的 EXE 或 DLL。文件会先核对 SHA-256，再存入应用私有目录。",
                          "This launcher contains no game code. Select your own compatible dev.15/16 ARM64 libtew1_game.so. PC EXE and DLL files cannot replace it. The SHA-256 is checked before installation in private storage."))
            .setNegativeButton(t("取消","Cancel"),null)
            .setPositiveButton(t("选择 .so 文件","Select .so"),(d,w)->{
                Intent intent=new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*").addCategory(Intent.CATEGORY_OPENABLE);
                try { a.startActivityForResult(intent,RUNTIME); }
                catch (Exception e) { info("Android",t("文件选择器不可用","No file picker")); }
            }).show();
    }
    private volatile File readyRuntime;

    private boolean auto() {
        return standalone() && new File(a.getApplicationInfo().nativeLibraryDir,"libbuilder.so").canExecute();
    }
    private boolean needsBuild() {
        return auto() && !hasLibrary();
    }
    String startText() {
        if(!standalone()) return t("开始游戏","START GAME");
        if(catalog==null || !catalog.status(game()).baseReady())return t("导入 GOG 游戏","IMPORT GOG GAME");
        if(hasLibrary())return t("开始游戏","START GAME");
        return auto()? t("生成运行库并启动","BUILD & PLAY") : t("导入本地运行库","IMPORT LOCAL RUNTIME");
    }
    private String buildNote() {
        return t("首次导入完成后，会用本机的 EvilWithin.exe 离线生成 ARM64 运行库。额外预留 1.5 GiB，可能耗时数十分钟或更久。请连接电源，保持前台并注意散热。已编译的部分可以续用。",
                 "The first import builds an ARM64 runtime offline from your EvilWithin.exe. Reserve 1.5 GiB extra. This may take tens of minutes or longer. Keep the app open, plugged in and ventilated. Completed units can be reused.");
    }
    private void buildRuntime() throws Exception {
        File image=new File(game(),"EvilWithin.exe");
        final long began=SystemClock.elapsedRealtime();
        readyRuntime=MobileAot.build(a,image,new MobileAot.Watch(){
            public void check() throws IOException {cancelled();}
            public void show(String phase,int n,int total) {
                a.runOnUiThread(()->{
                    if(dialog==null || stopped)return;
                    dialog.setTitle(t("首次准备 · 本机编译","First run · Local build"));
                    String task;
                    switch(phase){
                        case "CHECK":task=t("核对 GOG 主程序","Checking GOG executable");break;
                        case "DISCOVER":task=t("读取程序入口","Reading entry points");break;
                        case "CFG":task=t("分析代码分支","Analyzing branches");break;
                        case "EH":task=t("生成异常处理表","Building exception tables");break;
                        case "COMPILE":task=t("编译 ARM64 代码","Compiling ARM64 code");break;
                        case "LINK":task=t("链接并校验运行库","Linking and verifying runtime");break;
                        case "COOL":task=t("设备较热，降温后自动继续","Waiting for device to cool");break;
                        default:task=t("准备离线工具","Preparing offline tools");
                    }
                    long sec=(SystemClock.elapsedRealtime()-began)/1000L;
                    message.setText(task+(total>0?"  "+n+" / "+total:"")+
                        "\n"+String.format(Locale.ROOT,"%d:%02d",sec/60,sec%60)+t("  ·  请保持前台，取消后保留已完成的部分",
                        "  ·  Keep open. Cancel to pause after completed units."));
                    bar.setIndeterminate(total==0);
                    if(total>0)bar.setProgress((int)(1000L*n/total));
                });
            }
        });
    }
    private void promptBuild(Runnable onReady) {
        prompt().setTitle(t("生成 ARM64 运行库","Build ARM64 runtime"))
            .setMessage(buildNote())
            .setNegativeButton(t("取消","Cancel"),null)
            .setPositiveButton(t("开始编译","Build"),(d,w)->{
                begin();
                run(()->{
                    buildRuntime();
                    a.runOnUiThread(()->{
                        finish();
                        if(active() && !stopped)onReady.run();
                    });
                });
            }).show();
    }
    private void validatedStart(Runnable onReady) {
        if(!standalone()){onReady.run();return;}
        if(catalog==null || !catalog.status(game()).baseReady()){select();return;}
        if(!hasLibrary()){
            if(auto())promptBuild(onReady);else selectLibrary();
            return;
        }
        begin();
        run(()->{
            readyRuntime=null;
            if(MobileAot.present(a)) {
                try { readyRuntime=MobileAot.verified(a); }
                catch(IOException corrupt){
                    if(auto()){
                        a.runOnUiThread(()->{finish();if(active() && !stopped)promptBuild(onReady);});
                        return;
                    }
                    throw corrupt;
                }
            }else{
                GameImport.Plan plan=runtimeCatalog().plan(libDir().getCanonicalFile(),1,Collections.emptyMap(),noCache,this);
                if(!plan.missing.isEmpty() || lib().canWrite()){
                    if(auto()){
                        a.runOnUiThread(()->{finish();if(active() && !stopped)promptBuild(onReady);});
                        return;
                    }
                    throw new IOException(t("本地运行库校验失败。","Runtime verification failed."));
                }
                readyRuntime=lib();
            }
            a.runOnUiThread(()->{finish();if(active() && !stopped)onReady.run();});
        });
    }
    void start(Runnable onReady){validatedStart(onReady);}
    void loadLibrary(){
        if(!standalone()){System.loadLibrary("tew1_game");return;}
        File ready=readyRuntime;
        if(ready==null) throw new UnsatisfiedLinkError("Runtime not verified");
        System.load(ready.getAbsolutePath());
    }

    private GameImport runtimeCatalog() throws IOException {
        String row="1\t"+LIB_BYTES+"\t"+LIB_SHA+"\t"+LIB+"\n";
        return new GameImport(new ByteArrayInputStream(row.getBytes(StandardCharsets.UTF_8)));
    }
    private final GameImport.Verified noCache=new GameImport.Verified() {
        public boolean matches(GameImport.Item item,File file) { return false; }
        public void store(GameImport.Item item,File file) {}
    };
    private void begin() {
        stopped=false;
        last=0;
        a.importBusy(true);
        a.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        LinearLayout box=new LinearLayout(a);
        box.setOrientation(LinearLayout.VERTICAL);
        int px=(int)(22*a.getResources().getDisplayMetrics().density);
        box.setPadding(px,px,px,0);
        message=new TextView(a);
        message.setText(t("正在核对目录和文件…","Checking folders and files…"));
        box.addView(message);
        bar=new ProgressBar(a,null,android.R.attr.progressBarStyleHorizontal);
        bar.setIndeterminate(true);
        bar.setMax(1000);
        box.addView(bar);
        dialog=prompt().setTitle(t("文件检查与导入","Check & import"))
                .setView(box).setCancelable(false).setNegativeButton(t("取消","Cancel"),null).show();
        dialog.getButton(AlertDialog.BUTTON_NEGATIVE).setOnClickListener(v->{
            stopped=true;
            message.setText(t("正在停止，保留已完成的文件…","Stopping. Completed files will be kept…"));
            v.setEnabled(false);
        });
    }
    void destroy() {
        stopped=true;
        if (dialog!=null) dialog.dismiss();
    }
    private void finish() {
        if (dialog!=null) { dialog.dismiss(); dialog=null; }
        if (!active()) return;
        a.getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        a.importBusy(false);
    }
    public void step(String path,long done,long total,int index,int files,boolean verifying) throws IOException {
        cancelled();
        long now=SystemClock.elapsedRealtime();
        if (now-last<180 && done!=total) return;
        last=now;
        int v=total==0 ? 1000 : (int)(done*1000/total);
        String label=(verifying ? t("校验","Checking") : t("复制","Copying")+" "+index+"/"+files)+
            "  ·  "+String.format(Locale.ROOT,"%.1f%%",v/10.0)+"\n"+path+"\n"+
            GameImport.gib(done)+" / "+GameImport.gib(total);
        a.runOnUiThread(()->{
            if (dialog==null || stopped) return;
            message.setText(label);
            bar.setIndeterminate(false);
            bar.setProgress(v);
        });
    }
    private void cancelled() throws IOException { if (stopped) throw new InterruptedIOException(); }
    private interface Work { void execute() throws Exception; }
    private void run(Work job) {
        new Thread(()->{
            try { job.execute(); }
            catch (Exception ex) {
                a.runOnUiThread(()->{
                    finish();
                    info(stopped ? t("已停止","Stopped") : t("未完成","Not completed"),
                         (stopped ? "" : String.valueOf(ex.getMessage())+"\n\n")+
                         t("已完成的文件会保留。可重新选择目录，已导入本体可在主页继续编译。","Completed files are kept. Re-select the source or resume compilation on the home screen."));
                });
            }
        },"TEW1-Import").start();
    }
    private GameImport.Source from(Uri uri,long bytes) throws IOException {
        if (uri==null || !"content".equals(uri.getScheme())) throw new IOException("Invalid document");
        return new GameImport.Source(bytes,()->a.getContentResolver().openInputStream(uri));
    }
    private void scan(Uri tree,String id,String prefix,Map<String,GameImport.Source> sources) throws IOException {
        cancelled();
        Uri children=DocumentsContract.buildChildDocumentsUriUsingTree(tree,id);
        String[] cols={DocumentsContract.Document.COLUMN_DOCUMENT_ID,OpenableColumns.DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE,OpenableColumns.SIZE};
        try (Cursor c=a.getContentResolver().query(children,cols,null,null,null)) {
            if (c==null) throw new IOException(t("目录不可读","Cannot read folder"));
            while (c.moveToNext()) {
                cancelled();
                String child=c.getString(0),name=c.getString(1);
                if (name==null || child==null || name.contains("/") || name.contains("\\") ||
                        name.equals(".") || name.equals("..")) continue;
                String key=GameImport.key(prefix+name);
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2))) {
                    if (catalog.folder(key)) scan(tree,child,key+"/",sources);
                } else if (catalog.items.containsKey(key)) {
                    Uri file=DocumentsContract.buildDocumentUriUsingTree(tree,child);
                    if (sources.put(key,from(file,c.isNull(3)?-1:c.getLong(3)))!=null)
                        throw new IOException(t("重名文件 ","Duplicate file ")+key);
                }
            }
        }
    }
    private Map<String,GameImport.Source> readFiles(Intent data) throws IOException {
        List<Uri> uris=new ArrayList<>();
        if (data.getClipData()!=null) {
            for (int i=0;i<data.getClipData().getItemCount();i++) uris.add(data.getClipData().getItemAt(i).getUri());
        } else if (data.getData()!=null) uris.add(data.getData());
        Map<String,GameImport.Source> result=new HashMap<>();
        for (Uri u:uris) {
            cancelled();
            if (u==null) throw new IOException("Missing URI");
            try (Cursor c=a.getContentResolver().query(u,new String[]{OpenableColumns.DISPLAY_NAME,OpenableColumns.SIZE},null,null,null)) {
                if (c==null || !c.moveToFirst()) throw new IOException(t("文件不可读","Cannot read file"));
                long bytes=c.isNull(1)?-1:c.getLong(1);
                GameImport.Item item=catalog.single(c.getString(0),bytes);
                if (item==null || result.put(GameImport.key(item.path),from(u,bytes))!=null)
                    throw new IOException(t("文件名、大小不符或重复：","Unknown, mismatched or duplicate file: ")+c.getString(0));
            }
        }
        return result;
    }
    private void verify() {
        if (catalog==null || game()==null) { info("GOG",summary()); return; }
        begin();
        run(()->{
            File root=game().getCanonicalFile();
            receipts.edit().clear().apply();
            GameImport.Plan plan=catalog.plan(root,GameImport.ALL,Collections.emptyMap(),this,this);
            cancelled();
            int[] gaps=new int[4];
            for (String path:plan.missing)
                for (int i=0;i<4;i++) if ((catalog.items.get(GameImport.key(path)).group & (1<<i))!=0) gaps[i]++;
            StringBuilder result=new StringBuilder("SHA-256  ·  "+plan.skipped+" / "+catalog.items.size()+"\n");
            for (int i=0;i<4;i++) result.append("\n").append(i==0 ? t("本体","Base") : GameImport.DLC[i-1])
                    .append(gaps[i]==0 ? "  ✓" : t("  缺失或异常 ","  missing or invalid ")+gaps[i]);
            if (!plan.missing.isEmpty()) result.append("\n\n").append(examples(plan.missing));
            a.runOnUiThread(()->{ finish(); info(t("校验结果","Verification results"),result.toString()); });
        });
    }
    private String examples(List<String> paths) {
        return String.join("\n",paths.subList(0,Math.min(5,paths.size())))+(paths.size()>5 ? "\n…" : "");
    }
    void handle(int req,Intent data) {
        if (catalog==null || game()==null) { info("GOG",t("存储或清单不可用","Storage or catalog unavailable")); return; }
        begin();
        run(()->{
            boolean runtime=req==RUNTIME;
            File root=(runtime ? libDir() : game()).getCanonicalFile();
            GameImport index=runtime ? runtimeCatalog() : catalog;
            Map<String,GameImport.Source> src=new HashMap<>();
            int mask=GameImport.PATCH;
            if (runtime) src.put(LIB,from(data.getData(),-1));
            else if (req==MainActivity.REQ_IMPORT_FILES) src=readFiles(data);
            else {
                Uri tree=data.getData();
                if (tree==null) throw new IOException("Missing folder");
                String id=DocumentsContract.getTreeDocumentId(tree);
                String name=a.queryDisplayName(DocumentsContract.buildDocumentUriUsingTree(tree,id));
                String prefix="";
                if (req==ADD_FOLDER) {
                    if (!"base".equalsIgnoreCase(name) && !"virtualtextures".equalsIgnoreCase(name))
                        throw new IOException(t("请选择 base 或 virtualtextures 文件夹","Choose base or virtualtextures"));
                    prefix=GameImport.key(name)+"/";
                } else mask=req==FULL ? GameImport.ALL : GameImport.BASE;
                scan(tree,id,prefix,src);
            }
            if (src.isEmpty()) throw new IOException(t("没有匹配的游戏文件。请选包含 EvilWithin.exe、base、virtualtextures 的游戏根目录。","Select the folder containing EvilWithin.exe, base and virtualtextures."));
            GameImport.Plan plan=index.plan(root,mask,src,runtime ? noCache : this,this);
            cancelled();
            if (!plan.missing.isEmpty()) throw new IOException(t("缺少文件或大小不符，共 "+plan.missing.size()+" 项。请核对所选版本和目录。\n",
                    "Missing or wrong size: "+plan.missing.size()+". Check edition and folder.\n")+examples(plan.missing));
            long free=(runtime?a.getFilesDir():a.getExternalFilesDir(null)).getUsableSpace();
            final boolean compileAfter=!runtime && (mask==GameImport.BASE || mask==GameImport.ALL) && needsBuild();
            final long reserve=compileAfter?MobileAot.RESERVE:0;
            if(compileAfter && a.getFilesDir().getUsableSpace()<reserve)
                throw new IOException(t("本机编译需预留 1.5 GiB 内部空间。","Reserve 1.5 GiB of internal storage for local compilation."));
            if (!plan.fits(free-reserve)) throw new IOException(t("可用空间不足。需 ","Insufficient storage. Need ")+
                    GameImport.gib(plan.peak+268435456L+reserve)+t("，可用 ",", available ")+GameImport.gib(free));
            final int choice=mask;
            a.runOnUiThread(()->{
                finish();
                if (!active() || stopped) return;
                String title=runtime ? t("本地运行库","Local runtime") : choice==GameImport.ALL ?
                        t("本体 + 三个 DLC","Base + three DLC") : choice==GameImport.BASE ?
                        t("仅游戏本体","Base game only") : t("补充游戏文件","Add files");
                String detail=t("将复制 "+plan.pending.size()+" 个文件，已核验 "+plan.skipped+" 个。",
                        "Copy "+plan.pending.size()+" files, skip "+plan.skipped+" verified.")+
                        "\n"+t("复制量 ","Transfer ")+GameImport.gib(plan.bytes)+t("  ·  可用 ","  ·  Free ")+GameImport.gib(free);
                if (compileAfter) detail+="\n\n"+buildNote();
                if (plan.pending.isEmpty() && !compileAfter) {
                    if (runtime && !lib().setReadOnly()) info(title,t("无法设为只读","Cannot mark as read-only"));
                    else info(title,detail);
                    return;
                }
                prompt().setTitle(title).setMessage(detail+"\n\n"+
                        t("仅替换所选版本中未通过校验的游戏文件。请保持启动器在前台，勿拔出存储设备。",
                          "Only invalid or missing files in this selection are replaced. Keep the launcher in front and the source connected."))
                        .setNegativeButton(t("取消","Cancel"),null).setPositiveButton(t("确认导入","Import"),(d,w)->{
                            begin();
                            run(()->{
                                GameImport.copy(root,plan,runtime ? noCache : this,this);
                                if (compileAfter) {
                                    cancelled();
                                    if(!catalog.status(game()).baseReady()) throw new IOException("Incomplete game folder");
                                    buildRuntime();
                                }
                                if (runtime && !lib().setReadOnly()) throw new IOException("Cannot mark runtime read-only");
                                a.runOnUiThread(()->{
                                    finish();
                                    info(t("已完成","Completed"),runtime ? t("运行库校验通过","Runtime verified") :
                                            (compileAfter?t("已在本机生成运行库，可点「开始游戏」。\n","Runtime built. Tap Start Game.\n"):"")+summary()+dlc(catalog.status(game())));
                                });
                            });
                        }).show();
            });
        });
    }
}
