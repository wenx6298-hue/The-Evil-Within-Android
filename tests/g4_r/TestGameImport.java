package com.tew1.recomp.tew1;

import java.io.*;
import java.util.*;
import java.nio.file.*;
import java.nio.charset.StandardCharsets;
import java.util.stream.Stream;

/** Offline checks. Optional second argument reads one's GOG directory and copies into a temporary sandbox. */
public final class TestGameImport {
    static void check(boolean ok) { if (!ok) throw new AssertionError(); }
    static final GameImport.Progress quiet = (p,d,t,i,n,v) -> { check(0<=d && d<=t); };
    static final GameImport.Verified cache = new GameImport.Verified() {
        final Map<String,Long> verified = new HashMap<>();
        public boolean matches(GameImport.Item item, File f) {
            return Objects.equals(verified.get(item.sha + f), f.lastModified());
        }
        public void store(GameImport.Item item, File f) { verified.put(item.sha + f, f.lastModified()); }
    };
    static void fixtures(File dir) throws Exception {
        String row="1\t3\tba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\tbase/a.dat\n";
        GameImport g=new GameImport(new ByteArrayInputStream(row.getBytes(StandardCharsets.UTF_8)));
        File f=new File(dir,"base/a.dat");
        Files.createDirectories(f.getParentFile().toPath());
        Files.write(f.toPath(), new byte[]{10,20,30});
        for (String input : new String[]{"ab", "xyz", "abcd", "abc"}) {
            Map<String,GameImport.Source> m = Collections.singletonMap("base/a.dat", new GameImport.Source(-1,
                    () -> new ByteArrayInputStream(input.getBytes(StandardCharsets.UTF_8))));
            GameImport.Plan plan=g.plan(dir,1,m,cache,quiet);
            check(plan.pending.size()==1);
            try {
                GameImport.copy(dir,plan,cache,(p,d,t,i,n,v)->{ if ("abc".equals(input) && d==3) throw new InterruptedIOException(); });
                throw new AssertionError();
            } catch (IOException expected) {
                check(Arrays.equals(Files.readAllBytes(f.toPath()),new byte[]{10,20,30}));
                check(f.getParentFile().list().length==1);
            }
        }
        System.out.println("PASS: truncated, wrong hash, excess bytes, cancellation and old-file preservation");
    }

    public static void main(String[] args) throws Exception {
        GameImport g = new GameImport(new FileInputStream(args[0]));
        check(g.items.size()==274 && g.status(null).baseCount==186);
        Path tmp=Files.createTempDirectory(Paths.get("build").toAbsolutePath(),"import-test-").toRealPath();
        try {
            fixtures(tmp.resolve("fixtures").toFile());
            File dest=tmp.resolve("game").toFile();
            Map<String,GameImport.Source> all=new HashMap<>(),base=new HashMap<>();
            for (Map.Entry<String,GameImport.Item> e:g.items.entrySet()) {
                GameImport.Item item=e.getValue();
                GameImport.Source src=new GameImport.Source(item.bytes, ()->new FileInputStream(new File(args[1],item.path)));
                all.put(e.getKey(),src);
                if ((item.group & 1)!=0) base.put(e.getKey(),src);
            }
            GameImport.Plan small = g.plan(dest,1,all,cache,quiet);
            GameImport.Plan large = g.plan(dest,15,all,cache,quiet);
            check(small.bytes==41978665659L && small.pending.size()==186 && small.missing.isEmpty());
            check(large.bytes==62630080371L && large.pending.size()==274 && large.missing.isEmpty());
            check(!large.fits(large.bytes) && large.fits(large.bytes+268435456L));
            check(g.plan(dest,15,base,cache,quiet).missing.size()==88);
            check(g.plan(dest,1,base,cache,quiet).missing.isEmpty());
            check(g.single("EVILWITHIN.EXE",38104064).path.equals("EvilWithin.exe"));
            check(g.single("unknown.txt",-1)==null && g.single("EvilWithin.exe",3)==null);
            try { g.single("interface_zwei_kiddlc2.bk2",-1); throw new AssertionError(); }
            catch (IOException expected) {}
            System.out.println("PASS: 186 base, 274 full, 88 upgrades, missing files, storage, duplicate names");
            if (args.length==2) {
                check(dest.getParentFile().getUsableSpace() > large.bytes + (40L<<30));
                GameImport.Progress log=(path,d,t,i,n,v)->{
                    if (tmp.toFile().getUsableSpace()<(40L<<30)) throw new IOException("Low storage");
                    if (!v && d==t) System.out.println("Copied and hashed " + n + " files, " + t + " bytes");
                };
                GameImport.copy(dest,small,cache,log);
                GameImport.Status s=g.status(dest);
                check(s.baseReady() && s.dlcCount()==0 && s.found==186);
                GameImport.Plan upgrade=g.plan(dest,15,all,cache,quiet);
                check(upgrade.skipped==186 && upgrade.pending.size()==88 && upgrade.bytes==large.bytes-small.bytes);
                GameImport.copy(dest,upgrade,cache,log);
                s=g.status(dest);
                check(s.baseReady() && s.dlcCount()==3 && s.found==274);
                check(g.plan(dest,15,all,cache,quiet).skipped==274);
                System.out.println("PASS: real data, base to all three DLC, no duplicate copies");
            }
        } finally {
            try (Stream<Path> files=Files.walk(tmp)) {
                for (Path p:(Iterable<Path>)files.sorted(Comparator.reverseOrder())::iterator) {
                    if (!p.toAbsolutePath().normalize().startsWith(tmp)) throw new IOException("Unexpected test path");
                    Files.delete(p);
                }
            }
        }
    }
}
