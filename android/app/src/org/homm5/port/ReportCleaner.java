package org.homm5.port;

import java.util.ArrayList;
import java.util.Collection;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** Takes the player out of a log line before it leaves the device (SessionReport): names of profiles, players
 *  and computers, network and mail addresses, serial numbers, and the parts of paths the player named. What a
 *  diagnosis needs stays: the game's own folders, file names, settings, numbers and errors. Two passes: collect()
 *  over every file finds the names, line() removes them wherever they stand. Plain Java, no Android classes. */
final class ReportCleaner {
    private static final int TEXT = Pattern.CASE_INSENSITIVE | Pattern.UNICODE_CASE;
    /** key=value, key: value and "setvar key = value" of personal keys; an unquoted value may hold spaces. */
    private static final Pattern LABEL = Pattern.compile("(?<![\\p{L}\\p{N}])((?:[\\w.-]*[_.-])?(?:login|password|passwd|"
        + "nick(?:_?name)?|user(?:_?name)?|player(?:_?name)?|profile(?:_?name)?|host(?:_?name)?|computer(?:_?name)?|"
        + "machine(?:_?name)?|account(?:_?name)?|e-?mail|serial(?:no|_?number)?|imei|android_?id|ssid|bssid|cd_?key|"
        + "device_?name|phone|игрок|соперник|имя|логин|пароль|пользователь|компьютер|профиль))(\\s*[=:]\\s*)(\"[^\"]*\"|'[^']*'|[^,;=\"]*?(?=\\s+[\\w.%-]+=|[,;)]|\\s*$))", TEXT);
    /** LABEL's words: most lines have none, and the pattern itself is slow on a weak device. */
    private static final String[] LABEL_WORDS = ("login passw nick user player profile host computer machine account mail serial imei "
        + "android ssid cd_key cdkey device phone игрок соперник имя логин пароль пользователь компьютер профиль").split(" ");
    private static final Pattern SECRET_KEY = Pattern.compile("login|pass|key|imei|android_?id|serial|phone|логин|пароль", TEXT);
    private static final Pattern WINSOCK = Pattern.compile("(WinSock up: )(.*)(, \\d+ address)");
    private static final String NAME = "([^\\\\/\"<>|:*?\\r\\n]+?)";
    private static final Pattern PROFILE = Pattern.compile("(Profiles[\\\\/]+)(?!global\\w*\\.cfg|HallOfFame\\.sav)" + NAME
        + "(?=[\\\\/\")]|\\s->|\\s*$)", TEXT);
    private static final Pattern SAVE = Pattern.compile("(Saves[\\\\/]+)(?!(?:save|auto|quick)[\\w-]*\\.)" + NAME + "(?=\\.\\w{2,4}\\b)", TEXT);
    private static final Pattern HOME = Pattern.compile("([A-Z]:[\\\\/]+(?:Users|Documents and Settings)[\\\\/]+|/home/|/Users/)" + NAME
        + "(?=[\\\\/\")]|\\s->|\\s*$)", TEXT);
    private static final Pattern STORAGE = Pattern.compile("(/storage/emulated/\\d+|/storage/[^/\\s]+|/sdcard|/mnt/(?:sdcard|"
        + "media_rw/[^/\\s]+|user/\\d+/[^/\\s]+)|/data/media/\\d+)(?=/)", TEXT);
    /** Where a path of unknown length ends: the log's own punctuation. */
    private static final Pattern PATH_END = Pattern.compile("[\"'<>|;)\\r\\n]|, |: | -> | [\\w.-]+=");
    private static final Pattern OWN_FOLDER = Pattern.compile("^/(HeroesV|Android/(?:data|obb|media)/org\\.homm5\\.port)(?=/|$)", TEXT);
    private static final Pattern GAME_TAIL = Pattern.compile("/(?:bin|bina1|data|dataa1|datals|maps|music|video|profiles|usermods|"
        + "usercampaigns|hwcursors|duelpresets)/[^/]*$", TEXT);
    private static final Pattern MAIL = Pattern.compile("[^\\s@\"'<>=:,;(]+@[^\\s@\"'<>,;)]+\\.[^\\s@\"'<>,;).]+");
    private static final Pattern IPV4 = Pattern.compile("(?<!\\w)(?<!\\d\\.)(\\d{1,3})\\.(\\d{1,3})\\.(\\d{1,3})\\.(\\d{1,3})(:\\d+)?(?!\\w|\\.\\d)");
    private static final Pattern COLONS = Pattern.compile("(?<![\\w:])[0-9a-fA-F:]*:[0-9a-fA-F]*:[0-9a-fA-F:.]*(?:%\\w+)?(?![\\w:])");
    private static final Pattern MAC = Pattern.compile("(?<![\\w:-])(?:[0-9a-fA-F]{2}[:-]){5}[0-9a-fA-F]{2}(?![\\w:-])");
    private static final Pattern UUID = Pattern.compile("(?<!\\w)[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}(?!\\w)");
    /** Serial numbers without a label: 10-20 capitals and digits that are no hexadecimal number; 16 small ones. */
    private static final Pattern SERIAL = Pattern.compile("(?<![\\w-])(?:(?=(?:[A-Z]*\\d){4})(?=\\d*[A-F\\d]*[G-Z])[A-Z0-9]{10,20}"
        + "|(?=[a-z]*\\d)(?=[a-f0-9]*[g-z])[a-z0-9]{16})(?![\\w-])");
    private static final Pattern PACKET = Pattern.compile("^\\[network\\]\\s+[0-9A-Fa-f]{4}(?:\\s|$)");
    private static final Pattern GUEST_TEXT = Pattern.compile("(high bytes from \\w+: |default char from \\w+: |SetWindowTextW: |DrawTextA\\(\\w+, ).*");
    /** Words of the log itself: a player called "Map" is found by the labelled places only. */
    private static final Set<String> VOCABULARY = new LinkedHashSet<>(java.util.Arrays.asList(("start menu loading map ai town battle "
        + "cutscene game player players hero heroes user default profile profiles toe vanilla hof none true false null unknown all and "
        + "the for not off yes main data maps saves native opengl vulkan gles session scene perf hitch total limiter mixed cpu gpu file "
        + "shader texture lock pause end day size name host local localhost android arm mali adreno heroesv launcher renderer display "
        + "settings changed frame frames worst new old set get read write open close load save test").split(" ")));

    private final Map<String, String> folders = new LinkedHashMap<>();
    private final Set<String> names = new LinkedHashSet<>();
    private Pattern known;

    /** A folder the player chose, with the word that stands for it: "<game-toe>". */
    void folder(String path, String word) {
        if (path != null && path.length() > 3) folders.put(path, word);
    }

    /** A name found outside the logs: a profile's folder, the device's name. */
    void name(String value) {
        String name = value == null ? "" : value.trim();
        if (name.length() < 3 || name.length() > 80 || name.startsWith("<") || name.matches("[\\d.,:%x+-]+|\\.\\?A.*|.*\\.(?:cfg|xdb|txt|sav|pak|h5[a-z]|log)(?: .*)?")
            || VOCABULARY.contains(name.toLowerCase(Locale.ROOT))) return;
        if (names.add(name)) known = null;
    }

    void collect(String line) {
        Matcher m;
        if (line.contains("WinSock") && (m = WINSOCK.matcher(line)).find()) name(m.group(2));
        if (labelled(line))
            for (m = LABEL.matcher(line); m.find();) name(unquoted(m.group(3)));
        if (line.indexOf('/') < 0 && line.indexOf('\\') < 0) return;
        for (Pattern p : new Pattern[] {PROFILE, HOME})
            for (m = p.matcher(line); m.find();) name(m.group(2));
    }

    private static boolean labelled(String line) {
        if (line.indexOf('=') < 0 && line.indexOf(':') < 0) return false;
        String lower = line.toLowerCase(Locale.ROOT);
        for (String word : LABEL_WORDS) if (lower.contains(word)) return true;
        return false;
    }

    private static String unquoted(String value) {
        return value.length() >= 2 && (value.charAt(0) == '"' || value.charAt(0) == '\'') ? value.substring(1, value.length() - 1) : value;
    }

    /** The line without the player, or null: nothing of it may stay. */
    String line(String line) {
        if (PACKET.matcher(line).lookingAt()) return null;
        if (line.contains(" from ") || line.contains("Text")) line = GUEST_TEXT.matcher(line).replaceAll("$1<text>");
        if (line.contains("WinSock")) line = WINSOCK.matcher(line).replaceAll("$1<computer>$3");
        for (Map.Entry<String, String> folder : folders.entrySet()) line = line.replace(folder.getKey(), folder.getValue());
        if (known == null) known = knownNames();
        if (!names.isEmpty()) line = known.matcher(line).replaceAll("<name>");
        if (line.indexOf('/') >= 0 || line.indexOf('\\') >= 0) {
            line = PROFILE.matcher(line).replaceAll("$1<profile>");
            line = SAVE.matcher(line).replaceAll("$1<save>");
            line = HOME.matcher(line).replaceAll("$1<user>");
            line = storage(line);
        }
        if (labelled(line)) line = labels(line);
        if (line.indexOf('@') >= 0) line = MAIL.matcher(line).replaceAll("<mail>");
        line = addresses(line);
        if (count(line, '-') >= 4) line = UUID.matcher(line).replaceAll("<id>");
        return SERIAL.matcher(line).replaceAll("<id>");
    }

    /** Whole words only: a name inside a longer word is another word. Longest first: "Ann Lee" before "Ann". */
    private Pattern knownNames() {
        List<String> list = new ArrayList<>(names);
        list.sort((a, b) -> b.length() - a.length());
        StringBuilder all = new StringBuilder();
        for (String name : list) all.append(all.length() > 0 ? "|" : "").append(Pattern.quote(name));
        return Pattern.compile("(?<![\\p{L}\\p{N}])(?:" + all + ")(?![\\p{L}\\p{N}])", TEXT);
    }

    private static String labels(String line) {
        Matcher m = LABEL.matcher(line);
        StringBuffer out = new StringBuffer();
        while (m.find()) {
            String value = unquoted(m.group(3)).trim();
            boolean plain = value.isEmpty() || value.startsWith("<")
                || (value.matches("-?\\d{1,6}") && !SECRET_KEY.matcher(m.group(1)).find()) || value.matches("0|1|n/a");
            m.appendReplacement(out, Matcher.quoteReplacement(plain ? m.group() : m.group(1) + m.group(2) + "<removed>"));
        }
        return m.appendTail(out).toString();
    }

    /** Below a storage root only the port's own folder and the game's own subfolders keep their names. */
    private static String storage(String line) {
        Matcher m = STORAGE.matcher(line);
        StringBuilder out = new StringBuilder();
        int at = 0;
        while (m.find(at)) {
            Matcher end = PATH_END.matcher(line);
            int stop = end.find(m.end()) ? end.start() : line.length();
            String path = line.substring(m.end(), stop), root = m.group(1).toLowerCase(Locale.ROOT);
            out.append(line, at, m.start()).append(root.startsWith("/storage/emulated") || root.contains("sdcard") || root.startsWith("/data")
                ? m.group(1) : "/storage/<card>");
            Matcher tail = GAME_TAIL.matcher(path);
            if (OWN_FOLDER.matcher(path).find()) out.append(path);
            else out.append("/<folder>").append(tail.find() ? path.substring(tail.start()) : "");
            at = stop;
        }
        return out.append(line, at, line.length()).toString();
    }

    private static int count(String line, char c) {
        int n = 0;
        for (int i = line.indexOf(c); i >= 0; i = line.indexOf(c, i + 1)) ++n;
        return n;
    }

    private static String addresses(String line) {
        if (count(line, '.') >= 3) {
            Matcher m = IPV4.matcher(line);
            StringBuffer out = new StringBuffer();
            while (m.find()) {
                boolean address = true;
                for (int i = 1; i <= 4; ++i) address &= Integer.parseInt(m.group(i)) <= 255;
                String text = m.group(1) + "." + m.group(2) + "." + m.group(3) + "." + m.group(4);
                if (text.equals("0.0.0.0") || text.equals("127.0.0.1") || text.equals("255.255.255.255")) address = false;
                m.appendReplacement(out, Matcher.quoteReplacement(address ? "<address>" + (m.group(5) != null ? m.group(5) : "") : m.group()));
            }
            line = m.appendTail(out).toString();
        }
        if (count(line, ':') >= 5 || count(line, '-') >= 5) line = MAC.matcher(line).replaceAll("<mac>");
        if (count(line, ':') < 2) return line;
        Matcher m = COLONS.matcher(line);
        StringBuffer out = new StringBuffer();
        while (m.find()) {
            String text = m.group();
            int colons = text.length() - text.replace(":", "").length();
            boolean address = (text.contains("::") && text.length() > 3) || colons >= 4;     /* 12:34:56 is a time */
            m.appendReplacement(out, Matcher.quoteReplacement(address ? "<address>" : text));
        }
        return m.appendTail(out).toString();
    }
}
