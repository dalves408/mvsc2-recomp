package org.mvc2.recomp;

import java.util.LinkedHashMap;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/* A problem report's text without what is nobody's business: names, addresses of rooms and players, room keys. The same
 * one gets the same number all through a report, so it still tells who did what. Plain Java, so it can be tested anywhere. */
class ReportText {
    private final Map<String, String> mSeen = new LinkedHashMap<>();
    private final String mName;                 /* the player's own, wherever it stands; null: none, or too short to look for */

    private static final Pattern
        ROOM = Pattern.compile("(--lobby(?:-addr)? +\"?|room at |connected to |cannot resolve |leaving the room at )([^\"\\s;]+)"),
        ROOM_NAME = Pattern.compile("(in the room \")(.*?)(\" as )(.*)( \\(-?\\d+\\))"),
        AS = Pattern.compile("(joining the room at \\S+ as )(.+)"),
        WINNER = Pattern.compile("(, winner )(?!\\?)(.+)"),
        TOLD = Pattern.compile("(told the server: ).+"),
        ID = Pattern.compile("(?<![0-9A-Za-z])[0-9a-fA-F]{32,}(?![0-9A-Za-z])"),
        MAIL = Pattern.compile("[\\w.+-]+@[\\w-]+(\\.[\\w-]+)+"),
        V4 = Pattern.compile("(?<![\\w.])\\d{1,3}(?:\\.\\d{1,3}){3}(?![\\w.]*\\w)"),
        V6 = Pattern.compile("(?<![\\w:])(?=[0-9a-fA-F:]*[0-9a-fA-F])(?:[0-9a-fA-F]{0,4}:){4,7}[0-9a-fA-F]{0,4}(?![\\w:])|(?<![\\w:])(?:fe80|f[cd][0-9a-f]{2}|2[0-9a-f]{3}):[0-9a-fA-F:]*::?[0-9a-fA-F:]+"),
        SETTING = Pattern.compile("^(\\s*(?:name|server|public_name|address|id|\\w*(?:key|token|password|addr)\\w*)\\s*=)\\s*(.+)$", Pattern.CASE_INSENSITIVE);

    ReportText(String name) { mName = name != null && name.trim().length() >= 3 ? name.trim() : null; }

    private String as(String kind, String what) {
        String k = kind + ":" + what, v = mSeen.get(k);
        if (v == null) {
            int n = 1;
            for (String o : mSeen.keySet()) if (o.startsWith(kind + ":")) n++;
            mSeen.put(k, v = "<" + kind + "-" + n + ">");
        }
        return v;
    }
    private String each(Pattern p, String s, int group, String kind) {
        Matcher m = p.matcher(s);
        if (!m.find()) return s;
        StringBuilder b = new StringBuilder();
        int at = 0;
        do {
            if (m.group(group) == null || m.group(group).startsWith("<")) continue;
            b.append(s, at, m.start(group)).append(as(kind, m.group(group)));
            at = m.end(group);
        } while (m.find());
        return b.append(s, at, s.length()).toString();
    }

    /* One line. */
    String clean(String s) {
        if (s.indexOf('[') == 0 || s.contains("room") || s.contains("lobby")) {
            s = each(AS, s, 2, "player");
            s = each(ROOM_NAME, s, 4, "player");
            s = each(ROOM_NAME, s, 2, "room");
            s = each(WINNER, s, 2, "player");
            s = TOLD.matcher(s).replaceAll("$1<text>");
            s = each(ROOM, s, 2, "address");
        }
        s = each(ID, s, 0, "id");
        s = each(MAIL, s, 0, "mail");
        s = each(V4, s, 0, "address");
        s = each(V6, s, 0, "address");
        if (mName != null && s.contains(mName)) s = s.replace(mName, as("player", mName));
        return s;
    }
    /* One line of settings.ini. */
    String setting(String s) { return clean(SETTING.matcher(s).replaceAll("$1<left out>")); }

    /* For a test on a PC: java ReportText.java <file> [name] */
    public static void main(String[] a) throws Exception {
        ReportText t = new ReportText(a.length > 1 ? a[1] : null);
        for (String l : new String(java.nio.file.Files.readAllBytes(java.nio.file.Paths.get(a[0])), "UTF-8").split("\r?\n")) System.out.println(t.clean(t.setting(l)));
    }
}
