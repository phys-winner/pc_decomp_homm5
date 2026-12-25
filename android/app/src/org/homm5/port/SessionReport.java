package org.homm5.port;

import java.io.BufferedOutputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/** The ZIP a player sends with a complaint (launcher, "Send report"): each edition's current and two previous
 *  logs, the settings of its newest profile, and device.txt. Never a save, a map or any other file; every line
 *  goes through ReportCleaner. The files are read only. Plain Java, no Android classes. */
final class SessionReport {
    static final String[] LOGS = {"homm5.log", "homm5.1.log", "homm5.2.log"};
    /** A log longer than both parts keeps its beginning (the session's passport) and its end. */
    static final int HEAD = 256 << 10, TAIL = 1 << 20;

    private SessionReport() {}

    /** userdata: edition -> its writable folder. The cleaner already knows the names and folders of the app. */
    static void write(File out, Map<String, File> userdata, String device, ReportCleaner cleaner) throws IOException {
        Map<String, List<String>> texts = new LinkedHashMap<>();
        for (Map.Entry<String, File> edition : userdata.entrySet()) {
            File folder = edition.getValue();
            for (String log : LOGS) add(texts, edition.getKey() + "/" + log, new File(folder, log));
            for (File profiles : profileFolders(folder, 4)) {
                File newest = null;
                File[] files = profiles.listFiles();
                for (File file : files != null ? files : new File[0]) {
                    if (file.isFile() && setting(file, "global")) add(texts, edition.getKey() + "/" + file.getName(), file);
                    if (!file.isDirectory()) continue;
                    cleaner.name(file.getName());
                    File[] own = file.listFiles();
                    for (File cfg : own != null ? own : new File[0])
                        if (cfg.isFile() && setting(cfg, "user") && (newest == null || cfg.lastModified() > newest.lastModified())) newest = cfg;
                }
                if (newest != null) add(texts, edition.getKey() + "/" + newest.getName(), newest);
            }
        }
        for (List<String> lines : texts.values()) for (String line : lines) cleaner.collect(line);
        try (ZipOutputStream zip = new ZipOutputStream(new BufferedOutputStream(new FileOutputStream(out)))) {
            texts.put("device.txt", java.util.Arrays.asList(device.split("\n")));
            for (Map.Entry<String, List<String>> text : texts.entrySet()) {
                zip.putNextEntry(new ZipEntry(text.getKey()));
                for (String line : text.getValue()) {
                    String clean = cleaner.line(line);
                    if (clean != null) zip.write((clean + "\n").getBytes(StandardCharsets.UTF_8));
                }
                zip.closeEntry();
            }
        }
    }

    private static boolean setting(File file, String prefix) {
        String name = file.getName().toLowerCase(Locale.ROOT);
        return name.startsWith(prefix) && name.endsWith(".cfg");
    }

    /** <userdata>/Documents/My Games/.../Profiles, without following it into the saves. */
    private static List<File> profileFolders(File folder, int depth) {
        List<File> found = new ArrayList<>();
        File[] files = folder.listFiles(File::isDirectory);
        for (File file : files != null ? files : new File[0]) {
            if (file.getName().equalsIgnoreCase("Profiles")) found.add(file);
            else if (depth > 0) found.addAll(profileFolders(file, depth - 1));
        }
        return found;
    }

    private static void add(Map<String, List<String>> texts, String entry, File file) {
        if (!file.isFile() || file.length() == 0) return;
        try { texts.put(entry, lines(file)); }
        catch (IOException e) { texts.put(entry, java.util.Collections.singletonList("not readable: " + e.getClass().getSimpleName())); }
    }

    private static List<String> lines(File file) throws IOException {
        List<String> lines = new ArrayList<>();
        try (RandomAccessFile in = new RandomAccessFile(file, "r")) {
            long length = in.length();
            boolean whole = length <= HEAD + TAIL;
            part(in, whole ? (int) length : HEAD, false, !whole, lines);
            if (!whole) {
                lines.add("... " + (length - HEAD - TAIL >> 10) + " KiB left out ...");
                in.seek(length - TAIL);
                part(in, TAIL, true, false, lines);
            }
        }
        return lines;
    }

    /** Lines of the next `size` bytes; a cut first or last line is dropped. */
    private static void part(RandomAccessFile in, int size, boolean cutFirst, boolean cutLast, List<String> lines) throws IOException {
        byte[] bytes = new byte[size];
        int have = 0, read;
        while (have < size && (read = in.read(bytes, have, size - have)) > 0) have += read;
        ByteArrayOutputStream line = new ByteArrayOutputStream();
        boolean skip = cutFirst;
        for (int i = 0; i < have; ++i) {
            if (bytes[i] != '\n') { if (bytes[i] != '\r' && bytes[i] != 0) line.write(bytes[i]); continue; }
            if (!skip) lines.add(text(line.toByteArray()));
            skip = false;
            line.reset();
        }
        if (line.size() > 0 && !cutLast && !skip) lines.add(text(line.toByteArray()));
    }

    /** The port writes UTF-8; what the engine wrote itself is in the game's code page. */
    static String text(byte[] line) {
        try { return StandardCharsets.UTF_8.newDecoder().decode(ByteBuffer.wrap(line)).toString(); }
        catch (CharacterCodingException e) {
            Charset ansi = Charset.isSupported("windows-1251") ? Charset.forName("windows-1251") : StandardCharsets.ISO_8859_1;
            return new String(line, ansi);
        }
    }
}
