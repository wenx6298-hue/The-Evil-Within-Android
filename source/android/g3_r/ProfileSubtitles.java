package com.tew1.recomp.tew1;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Arrays;

// No Android dependencies, so the desktop tests exercise the shipping codec and file transaction.
final class ProfileSubtitles {
    static final String PATH = "Documents/My Games/TangoGameworks/The Evil Within/base/savegame/profile.bin";
    private static final byte[] MAGIC = {(byte)0xcf, (byte)0xa4, (byte)0xc1, (byte)0x92, 5, 0x2b};
    interface Marker {
        boolean done();
        void mark() throws IOException;
    }

    static boolean allowed(String folder) {
        return "user".equals(folder) || "p6-dev13-user-copy".equals(folder);
    }

    private static MessageDigest digest(String algorithm) {
        try {
            return MessageDigest.getInstance(algorithm);
        } catch (NoSuchAlgorithmException ex) {
            throw new AssertionError(ex);
        }
    }

    static String sha(byte[] data) {
        StringBuilder hex = new StringBuilder();
        for (byte b : digest("SHA-256").digest(data))
            hex.append(Integer.toHexString((b & 255) | 256).substring(1));
        return hex.toString();
    }

    private static int checksum(byte[] data, int start) {
        MessageDigest md = digest("MD5");
        md.update(data, start, data.length - start);
        ByteBuffer words = ByteBuffer.wrap(md.digest()).order(ByteOrder.LITTLE_ENDIAN);
        return words.getInt() ^ words.getInt() ^ words.getInt() ^ words.getInt();
    }

    static boolean valid(byte[] data) {
        if (data.length < 0x2f) return false;
        for (int i = 0; i < MAGIC.length; ++i) if (data[16+i] != MAGIC[i]) return false;
        ByteBuffer be = ByteBuffer.wrap(data);
        return be.getInt(4) == checksum(data, 8) && be.getInt(0) == checksum(data, 4);
    }

    static byte[] enable(byte[] original) throws IOException {
        if (!valid(original)) throw new IOException("Invalid profile header or checksum");
        byte[] data = original.clone();
        data[0x2e] |= 1;
        ByteBuffer be = ByteBuffer.wrap(data);
        be.putInt(4, checksum(data, 8));
        be.putInt(0, checksum(data, 4));
        if (data.length != original.length || !valid(data)) throw new IOException("Profile checksum failure");
        for (int i = 8; i < data.length; ++i)
            if (data[i] != original[i] && i != 0x2e) throw new IOException("Profile delta at " + i);
        return data;
    }

    private static void syncNew(File file, byte[] bytes) throws IOException {
        if (!file.createNewFile()) throw new IOException("Existing file " + file);
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(bytes);
            out.getFD().sync();
        }
    }

    static synchronized String migrate(File root, String folder, Marker marker) throws IOException {
        if (!allowed(folder) || !folder.equals(root.getName()) || marker.done()) return "PROFILE_SUBTITLE_SKIPPED";
        File profile = new File(root, PATH);
        if (!profile.getCanonicalFile().equals(profile.getAbsoluteFile()))
            throw new IOException("Unexpected profile path");
        if (Files.notExists(profile.toPath()) && "user".equals(folder)) {
            // New profiles already use the patched default. Respect subsequent user changes.
            marker.mark();
            return "PROFILE_SUBTITLE_NEW";
        }
        byte[] original = Files.readAllBytes(profile.toPath());
        String before = sha(original);
        if (!valid(original)) throw new IOException("Invalid profile header or checksum " + before);
        if ((original[0x2e] & 1) != 0) {
            marker.mark();
            return "PROFILE_SUBTITLE_ENABLED sha256=" + before;
        }
        File dir = new File(root, "backups");
        if (!dir.getCanonicalFile().equals(dir.getAbsoluteFile()) || (!dir.isDirectory() && !dir.mkdir()))
            throw new IOException("Unsafe backup directory");
        File backup = new File(dir, "profile.bin.pre-dev13." + before);
        if (!backup.exists()) syncNew(backup, original);
        if (!backup.getCanonicalFile().equals(backup.getAbsoluteFile()) ||
                !before.equals(sha(Files.readAllBytes(backup.toPath()))))
            throw new IOException("Profile backup verification failed");
        byte[] updated = enable(original);
        String after = sha(updated);
        File tmp = new File(profile.getParentFile(), "profile.bin.tmp");
        syncNew(tmp, updated);
        byte[] check = Files.readAllBytes(tmp.toPath());
        if (!valid(check) || !after.equals(sha(check)) || !Arrays.equals(original, Files.readAllBytes(profile.toPath())))
            throw new IOException("Profile changed or staging failed");
        // Windows File.renameTo refuses to replace an existing destination.
        // Both paths require same-directory atomic replacement, never unlink first.
        if (File.separatorChar == '\\') {
            Files.move(tmp.toPath(),profile.toPath(),StandardCopyOption.ATOMIC_MOVE,
                    StandardCopyOption.REPLACE_EXISTING);
        } else if (!tmp.renameTo(profile)) {
            throw new IOException("Atomic profile rename failed");
        }
        marker.mark();
        return "PROFILE_SUBTITLE_MIGRATED before=" + before + " after=" + after + " backup=" + backup;
    }
    private ProfileSubtitles() {}
}
