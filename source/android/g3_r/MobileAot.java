package com.tew1.recomp.tew1;

import android.content.Context;
import android.os.PowerManager;
import android.os.SystemClock;
import android.util.Log;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Locale;
import java.util.zip.*;

final class MobileAot {
    static final long RESERVE=1536L<<20;
    private static final String KEY="5a43d29740ed115dafc219369a3f731dea797116289fbbe7aeee3780c32391ba";
    private static final String TAG="TEW1_AOT";
    private static final String LIB="libtew1_game.so";
    interface Watch {
        void check() throws IOException;
        void show(String phase, int current, int total);
    }
    private static File work(Context c) { return new File(c.getNoBackupFilesDir(),"compiler-"+KEY); }
    private static File output(Context c) { return new File(c.getFilesDir(),"compiled/"+KEY+"/"+LIB); }
    static boolean present(Context c) {
        File f=output(c);
        return f.isFile() && !f.canWrite() && f.length()>0 && new File(f.getParentFile(),"verified").isFile();
    }
    static File verified(Context c) throws Exception {
        File f=output(c);
        if (!present(c)) throw new IOException("No local runtime");
        try(DataInputStream in=new DataInputStream(new FileInputStream(new File(f.getParentFile(),"verified")))) {
            if(!Probe.SHA.equals(in.readUTF()) || !KEY.equals(in.readUTF()) || f.length()!=in.readLong() ||
                !hash(f).equals(in.readUTF())) throw new IOException("Runtime checksum mismatch");
        }
        return f;
    }
    private static String hash(File f) throws Exception {
        MessageDigest md=MessageDigest.getInstance("SHA-256");
        byte[] b=new byte[262144];
        try(InputStream in=new FileInputStream(f)) {
            int n;
            while ((n=in.read(b))!=-1) md.update(b,0,n);
        }
        StringBuilder s=new StringBuilder();
        for (byte n:md.digest()) s.append(String.format(Locale.ROOT,"%02x",n&255));
        return s.toString();
    }
    private static void directory(File f) throws IOException {
        if (!f.isDirectory()&&!f.mkdirs()) throw new IOException("Cannot create private storage");
    }
    private static void copy(InputStream in,File dest,Watch w) throws Exception {
        byte[] b=new byte[131072];
        try(OutputStream o=new BufferedOutputStream(new FileOutputStream(dest))) {
            for(int n;(n=in.read(b))!=-1;) { w.check(); o.write(b,0,n); }
        }
    }
    private static void prepare(Context c,File root,Watch w) throws Exception {
        File kit=new File(root,"kit");
        File done=new File(root,"kit.complete");
        if(done.isFile() && kit.isDirectory())return;
        directory(kit);
        File file=new File(root,"tools.zip");
        try(InputStream in=c.getAssets().open("compiler.zip")) { copy(in,file,w); }
        if(!KEY.equals(hash(file)))throw new IOException("Compiler archive mismatch");
        String prefix=kit.getCanonicalPath()+"/";
        try(ZipInputStream zip=new ZipInputStream(new BufferedInputStream(new FileInputStream(file)))) {
            for(ZipEntry e;(e=zip.getNextEntry())!=null;) {
                w.check();
                File dest=new File(kit,e.getName());
                if(!dest.getCanonicalPath().startsWith(prefix)) throw new IOException("Invalid tool path");
                if(!e.isDirectory()) { directory(dest.getParentFile());copy(zip,dest,w); }
            }
        }
        if(!file.delete() || !done.createNewFile()) throw new IOException("Cannot finalize toolchain");
    }
    private static void cleanup(File dir) {
        if(android.system.OsConstants.S_ISLNK(mode(dir)))return;
        File[] files=dir.listFiles();
        if(files!=null)for(File f:files)cleanup(f);
        dir.delete();
    }
    private static int mode(File f) {
        try{return android.system.Os.lstat(f.getAbsolutePath()).st_mode;}
        catch(Exception ignored){return android.system.OsConstants.S_IFLNK;}
    }
    static synchronized File build(Context c,File exe,Watch w) throws Exception {
        if(present(c)) {
            try{return verified(c);}catch(IOException ignored){ Log.w(TAG,"Rebuilding invalid local runtime"); }
        }
        w.show("PREPARE",0,0);
        if(!exe.isFile()||exe.length()!=Probe.SIZE || !Probe.SHA.equals(hash(exe)))
            throw new IOException("EvilWithin.exe SHA-256 mismatch");
        File root=work(c);
        directory(root);
        if(root.getUsableSpace()<RESERVE)throw new IOException("Need 1.5 GiB of internal storage");
        File image=new File(root,"EvilWithin.exe");
        try(InputStream in=new FileInputStream(exe)){copy(in,image,w);}
        if(!Probe.SHA.equals(hash(image)))throw new IOException("Input changed");
        prepare(c,root,w);
        File stop=new File(root,"stop"),pause=new File(root,"pause");
        stop.delete();pause.delete();
        String nativeDir=c.getApplicationInfo().nativeLibraryDir;
        File runner=new File(nativeDir,"libbuilder.so");
        if(!runner.canExecute()||!new File(nativeDir,"libzig.so").canExecute())
            throw new IOException("Compiler not installed");
        ProcessBuilder pb=new ProcessBuilder(runner.getPath(),root.getCanonicalPath(),nativeDir,image.getAbsolutePath());
        pb.directory(root);
        pb.environment().clear();
        pb.environment().put("PATH","/system/bin");
        pb.environment().put("ANDROID_ROOT","/system");
        pb.environment().put("ANDROID_DATA","/data");
        pb.environment().put("LD_LIBRARY_PATH",nativeDir);
        pb.redirectErrorStream(true);
        File log=new File(root,"build.log");
        pb.redirectOutput(log);
        PowerManager power=c.getSystemService(PowerManager.class);
        Process child=pb.start();
        String result=null;
        boolean completed=false;
        try(RandomAccessFile in=new RandomAccessFile(log,"r")){
            String phase="PREPARE"; int count=0,total=0;
            boolean paused=false;
            while(true){
                w.check();
                boolean running=child.isAlive();
                String line;
                while((line=in.readLine())!=null) {
                    Log.i(TAG,line);
                    if(line.startsWith("AOT DONE "))result=line;
                    else if(line.startsWith("AOT ")||line.startsWith("CFG ")) {
                        String[] fields=line.split(" ");
                        if(fields.length==4) {
                            boolean cfg=fields[0].equals("CFG");
                            phase=cfg?"CFG":fields[1];
                            count=Integer.parseInt(fields[cfg?1:2]); total=Integer.parseInt(fields[3]);
                            if(!paused)w.show(phase,count,total);
                        }
                    }
                }
                if(!running) break;
                int thermal=power.getCurrentThermalStatus();
                if(!paused && thermal>=PowerManager.THERMAL_STATUS_SEVERE){
                    pause.createNewFile();paused=true;w.show("COOL",count,total);
                }else if(paused&&thermal<=PowerManager.THERMAL_STATUS_LIGHT){
                    pause.delete();paused=false;w.show(phase,count,total);
                }
                SystemClock.sleep(450);
            }
            completed=true;
            if(child.waitFor()!=0 || result==null) throw new IOException("ARM64 build failed ("+phase+" "+count+").");
        } finally {
            if(!completed) {
                stop.createNewFile();pause.delete();
                if(!child.waitFor(12,java.util.concurrent.TimeUnit.SECONDS)) child.destroyForcibly();
            }
        }
        File built=new File(root,"out/candidate.so");
        String[] parts=result.split(" ");
        if(parts.length!=4 || built.length()!=Long.parseLong(parts[2]) || !parts[3].equals(hash(built)))
            throw new IOException("Generated file mismatch");
        w.check();
        File dest=output(c),folder=dest.getParentFile();
        directory(folder);
        File receipt=new File(folder,"receipt.tmp");
        try(DataOutputStream out=new DataOutputStream(new FileOutputStream(receipt))){
            out.writeUTF(Probe.SHA);out.writeUTF(KEY);out.writeLong(built.length());out.writeUTF(parts[3]);
        }
        if(!built.setReadOnly() || !built.renameTo(dest)||!receipt.renameTo(new File(folder,"verified")))
            throw new IOException("Cannot commit private runtime");
        File runtime=verified(c);
        cleanup(root);
        return runtime;
    }
}
