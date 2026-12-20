package com.tew1.recomp.tew1;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.*;

/** Shared by Android SAF and the desktop regression tests. All sizes are bytes. */
final class GameImport {
    static final int BASE = 1, ALL = 15, PATCH = 0;
    static final String[] DLC = {"The Assignment", "The Consequence", "The Executioner"};
    static String key(String path) { return path.toLowerCase(Locale.ROOT); }
    static String gib(long bytes) {
        if (bytes < 1024) return bytes + " B";
        if (bytes < 1048576) return String.format(Locale.ROOT,"%.1f KiB",bytes / 1024.0);
        if (bytes < 1073741824) return String.format(Locale.ROOT,"%.1f MiB",bytes / 1048576.0);
        return String.format(Locale.ROOT, "%.2f GiB", bytes / 1073741824.0);
    }

    static class Item {
        final int group;
        final String path, sha;
        final long bytes;
        Item(int group, long bytes, String sha, String path) {
            this.group = group;
            this.bytes = bytes;
            this.sha = sha;
            this.path = path;
        }
        boolean present(File dir) {
            File f = new File(dir, path);
            return f.isFile() && f.length() == bytes;
        }
    }
    final Map<String,Item> items = new LinkedHashMap<>();
    private final Set<String> folders = new HashSet<>();
    GameImport(InputStream input) throws IOException {
        try (BufferedReader r = new BufferedReader(new InputStreamReader(input, StandardCharsets.UTF_8))) {
            String s;
            while ((s = r.readLine()) != null) {
                String[] p = s.split("\t", -1);
                if (p.length != 4 || !p[2].matches("[a-f0-9]{64}") ||
                    !p[3].matches("[a-zA-Z0-9_ .-]+(/[a-zA-Z0-9_ .-]+)*") ||
                    p[3].contains("..")) throw new IOException("Bad catalog row");
                Item item = new Item(Integer.parseInt(p[0]), Long.parseLong(p[1]), p[2], p[3]);
                String path = key(item.path);
                if (item.bytes < 0 || item.group < 1 || item.group > ALL || items.put(path, item) != null)
                    throw new IOException("Bad catalog item");
                for (int i = path.indexOf('/'); i >= 0; i = path.indexOf('/', i+1))
                    folders.add(path.substring(0, i));
            }
        }
        if (items.isEmpty()) throw new IOException("Empty catalog");
    }
    boolean folder(String path) { return folders.contains(key(path)); }
    Item single(String name, long size) throws IOException {
        Item match = null;
        for (Item item : items.values()) {
            if (!item.path.substring(item.path.lastIndexOf('/')+1).equalsIgnoreCase(name)) continue;
            if (size >= 0 && size != item.bytes) continue;
            if (match != null) throw new IOException("Duplicate name / 重名文件，请改用目录导入: " + name);
            match = item;
        }
        return match;
    }

    static final class Status {
        final int[] missing = new int[4];
        int baseCount, total, found;
        boolean baseReady() { return baseCount != 0 && missing[0] == 0; }
        int dlcCount() {
            int count = 0;
            for (int i=1;i<=3;i++) if (missing[i] == 0) count++;
            return count;
        }
    }
    Status status(File root) {
        Status s = new Status();
        for (Item item: items.values()) {
            s.total++;
            if ((item.group & BASE) != 0) s.baseCount++;
            if (root != null && item.present(root)) s.found++;
            else for (int i=0;i<4;i++) if ((item.group & (1<<i)) != 0) s.missing[i]++;
        }
        return s;
    }

    interface Open { InputStream open() throws IOException; }
    static final class Source {
        final long bytes;
        final Open stream;
        Source(long bytes, Open stream) { this.bytes=bytes; this.stream=stream; }
    }
    interface Progress {
        void step(String path, long done, long total, int index, int files, boolean verifying) throws IOException;
    }
    interface Verified {
        boolean matches(Item item, File file);
        void store(Item item, File file);
    }
    static final class Plan {
        final LinkedHashMap<Item,Source> pending = new LinkedHashMap<>();
        final List<String> missing = new ArrayList<>();
        int skipped;
        long bytes, peak;
        void add(Item item, Source source, File dest) {
            pending.put(item, source);
            // The complete replacement is staged next to the old file before rename.
            peak = Math.max(peak, delta + item.bytes);
            delta += item.bytes - (dest.isFile() ? dest.length() : 0);
            bytes += item.bytes;
        }
        private long delta;
        boolean fits(long free) { return pending.isEmpty() || free >= peak + 256L*1024*1024; }
    }
    static void checkPath(File root, File dest) throws IOException {
        if (!dest.getCanonicalFile().equals(dest.getAbsoluteFile()) ||
                !dest.toPath().normalize().startsWith(root.toPath()) || dest.isDirectory())
            throw new IOException("Invalid target / 目标路径异常: " + dest.getName());
    }
    Plan plan(File root, int choice, Map<String,Source> sources, Verified cache, Progress progress)
            throws IOException {
        Plan plan = new Plan();
        byte[] buffer = new byte[1024 * 1024];
        for (Map.Entry<String,Item> e: items.entrySet()) {
            Item item=e.getValue();
            Source src=sources.get(e.getKey());
            if (choice == PATCH ? src == null : (item.group & choice) == 0) continue;
            File dest = new File(root, item.path);
            checkPath(root, dest);
            if (item.present(root)) {
                boolean ok = cache.matches(item, dest);
                if (!ok) {
                    try (InputStream in = new FileInputStream(dest)) {
                        ok = transfer(item, in, null, buffer, progress, 0, item.bytes, 0, 0);
                    }
                    if (ok) cache.store(item, dest);
                }
                if (ok) { plan.skipped++; continue; }
            }
            if (src == null || (src.bytes >= 0 && src.bytes != item.bytes))
                plan.missing.add(item.path);
            else plan.add(item, src, dest);
        }
        return plan;
    }
    private static boolean transfer(Item item, InputStream in, OutputStream out, byte[] buf,
                                    Progress progress, long done, long total, int index, int files)
            throws IOException {
        if (in == null) throw new IOException("Cannot read / 无法读取: " + item.path);
        MessageDigest sha;
        try { sha = MessageDigest.getInstance("SHA-256"); }
        catch (NoSuchAlgorithmException ex) { throw new IOException(ex); }
        long count = 0;
        progress.step(item.path, done, total, index, files, out == null);
        for (int n; (n = in.read(buf)) != -1;) {
            if (n == 0 || n > item.bytes - count) return false;
            if (out != null) out.write(buf, 0, n);
            sha.update(buf, 0, n);
            count += n;
            progress.step(item.path, done+count, total, index, files, out == null);
        }
        if (count != item.bytes) return false;
        byte[] digest = sha.digest();
        for (int i=0;i<digest.length;i++)
            if ((digest[i]&255) != Integer.parseInt(item.sha.substring(i*2,i*2+2),16)) return false;
        return true;
    }
    static synchronized void copy(File root, Plan plan, Verified cache, Progress progress) throws IOException {
        if (!plan.missing.isEmpty()) throw new IOException("Incomplete input / 文件不完整");
        int index=0;
        long done=0;
        byte[] buffer=new byte[1024*1024];
        for (Map.Entry<Item,Source> entry: plan.pending.entrySet()) {
            Item item=entry.getKey();
            File dest = new File(root, item.path);
            checkPath(root, dest);
            File parent = dest.getParentFile();
            if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("mkdir: " + item.path);
            File part = new File(parent, "." + dest.getName() + ".tew-part");
            checkPath(root, part);
            Files.deleteIfExists(part.toPath());
            try {
                try (InputStream in=entry.getValue().stream.open();
                     FileOutputStream out=new FileOutputStream(part)) {
                    if (!transfer(item, in, out, buffer, progress, done, plan.bytes, ++index, plan.pending.size()))
                        throw new IOException("Size or SHA-256 mismatch / 文件校验失败: " + item.path);
                    out.getFD().sync();
                }
                Files.move(part.toPath(), dest.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
                cache.store(item, dest);
                done += item.bytes;
            } finally {
                Files.deleteIfExists(part.toPath());
            }
        }
    }
}
