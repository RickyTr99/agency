package odin.recomp;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.os.Bundle;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.view.animation.PathInterpolator;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;

/**
 * The app's first screen, dressed like the game's own menus: a rail with the sections on the left, Play and the graphics
 * profiles in the first one. Plain focusable views, so touch, the D-pad and the left stick work the Android way. A opens
 * a setting, then left and right change it; L1 and R1 change the section, B goes back and Start plays.
 */
public final class MainActivity extends Activity {
    /** A setting with a few values. {@code shipped} is what crackdown.toml sets when the player chose nothing. */
    static final class Choice {
        final String key, shipped;
        final int label;
        final String[] values;
        private final Object[] names;  // texts, or string resources

        Choice(String key, int label, String shipped, String[] values, Object... names) {
            this.key = key;
            this.label = label;
            this.shipped = shipped;
            this.values = values;
            this.names = names;
        }

        int index(String value) {
            for (int i = 0; i < values.length; i++) if (values[i].equals(value)) return i;
            return 0;
        }

        String name(Context context, int i) {
            return names[i] instanceof Integer ? context.getString((Integer) names[i]) : (String) names[i];
        }
    }

    private static Choice toggle(String key, int label) {
        return new Choice(key, label, "false", new String[] {"false", "true"}, R.string.off, R.string.on);
    }

    private static Choice onMap(String key, int label) {
        return new Choice(key, label, "0", new String[] {"0", "1", "2"}, R.string.off, R.string.minimap, R.string.both_maps);
    }

    private static final Choice FRAME_RATE = new Choice("crackdown.frame_rate", R.string.frame_rate, "30",
            new String[] {"30", "60"}, "30", "60");
    private static final Choice RESOLUTION = new Choice("gpu.xenos.native_scale", R.string.resolution, "6",
            new String[] {"4", "5", "6", "8"}, "720p", "900p", "1080p", "1440p");
    private static final Choice HEALTH = toggle("crackdown.cheat_infinite_health", R.string.infinite_health);
    /** The ones the quick menu offers: the game takes them without a restart. */
    static final Choice[] WHILE_PLAYING = {FRAME_RATE, RESOLUTION, HEALTH};

    private static final Choice[] GRAPHICS = {RESOLUTION, FRAME_RATE,
        new Choice("crackdown.field_of_view", R.string.field_of_view, "70", new String[] {"70", "75", "80", "85", "90"},
                "70\u00b0", "75\u00b0", "80\u00b0", "85\u00b0", "90\u00b0"),
        toggle("crackdown.show_frame_counter", R.string.show_fps)};
    private static final Choice LANGUAGE = new Choice("crackdown.language", R.string.language, "\"en-US\"",
                new String[] {"\"it-IT\"", "\"en-US\"", "\"fr-FR\"", "\"de-DE\"", "\"es-ES\""},
                "Italiano", "English", "Fran\u00e7ais", "Deutsch", "Espa\u00f1ol");
    private static final Choice[] GAME = {LANGUAGE,
        toggle("crackdown.skip_intro", R.string.skip_intro), toggle("crackdown.free_aim", R.string.free_aim),
        new Choice("crackdown.button_prompts", R.string.button_prompts, "\"auto\"",
                new String[] {"\"auto\"", "\"xbox\"", "\"playstation\""}, R.string.auto, "Xbox", "PlayStation")};
    private static final Choice[] CHEATS = {HEALTH,
        toggle("crackdown.cheat_infinite_ammo", R.string.infinite_ammo),
        toggle("crackdown.cheat_infinite_grenades", R.string.infinite_grenades),
        toggle("crackdown.cheat_infinite_vehicle_health", R.string.vehicle_health),
        toggle("crackdown.cheat_no_fall_damage", R.string.no_fall_damage),
        new Choice("crackdown.cheat_movement_speed", R.string.movement_speed, "0", new String[] {"0", "2", "4", "6"},
                "1x", "2x", "4x", "6x"),
        new Choice("crackdown.cheat_vehicle_speed", R.string.vehicle_speed, "0", new String[] {"0", "2", "4", "6"},
                "1x", "2x", "4x", "6x"),
        new Choice("crackdown.cheat_jump_height", R.string.jump_height, "0", new String[] {"0", "2", "4", "8", "15"},
                "1x", "2x", "4x", "8x", "15x"),
        onMap("crackdown.cheat_agility_orbs_on_map", R.string.agility_orbs),
        onMap("crackdown.cheat_hidden_orbs_on_map", R.string.hidden_orbs)};

    private static final int[] TAB_NAMES = {R.string.play, R.string.graphics, R.string.game, R.string.cheats, R.string.achievements};
    private static final String[] TAB_ICONS = {"play", "screen", "pad", "star", "medal"};
    private static final Choice[][] TAB_CHOICES = {null, GRAPHICS, GAME, CHEATS, null};
    /** Name, resolution, frame rate. */
    private static final Object[][] PROFILES = {
        {R.string.profile_saver, "4", "30"}, {R.string.profile_sharp, "6", "30"}, {R.string.profile_smooth, "6", "60"}};
    /** By Installer code. */
    private static final int[] PROBLEMS = {0, 0, R.string.wrong_file, R.string.wrong_version, R.string.damaged_file,
        R.string.no_space, R.string.install_failed};
    private static final int GAME_TAB = 2, ACHIEVEMENTS_TAB = 4;
    private static final int PICK_GAME = 1, PICK_PACK = 2;
    private static final int RAIL = 96;
    static final int TOP = 50;  // the top is where the console draws its own performance bar

    private final List<View> tabs = new ArrayList<>();
    private PlayerSettings settings;
    private FrameLayout root, page;
    private View dim;
    private float dp;
    private int tab = -1;
    private Runnable cancelEdit;  // while a setting is open: puts its old value back
    private Sheet sheet;  // on top of everything while a question or a copy is on
    private boolean picking;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        dp = getResources().getDisplayMetrics().density;
        settings = new PlayerSettings(this);
        if (settings.get(LANGUAGE.key, null) == null) {  // the first time, the device's language if the game has it
            String device = "\"" + getResources().getConfiguration().getLocales().get(0).getLanguage() + "-";
            for (String value : LANGUAGE.values) if (value.startsWith(device)) settings.set(LANGUAGE.key, value);
        }

        root = new FrameLayout(this);
        root.setBackgroundColor(Panel.NIGHT);
        Bitmap picture = GameArt.load(this, GameArt.CITY);
        if (picture != null) {
            ImageView city = new ImageView(this);
            city.setScaleType(ImageView.ScaleType.CENTER_CROP);
            city.setImageBitmap(picture);
            root.addView(city, fill());
        }
        View shade = new View(this);
        shade.setBackground(new GradientDrawable(GradientDrawable.Orientation.LEFT_RIGHT,
                new int[] {0xf2050922, 0xb8081040, 0x22081040}));
        root.addView(shade, fill());
        dim = new View(this);
        dim.setBackgroundColor(0xb3050922);
        root.addView(dim, fill());

        page = new FrameLayout(this);
        page.setClipChildren(false);
        FrameLayout.LayoutParams place = fill();
        place.leftMargin = px(RAIL);
        root.addView(page, place);
        root.addView(rail(), new FrameLayout.LayoutParams(px(RAIL), ViewGroup.LayoutParams.MATCH_PARENT));
        setContentView(root);
        show(state == null ? 0 : state.getInt("tab"), false);
        enter();
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putInt("tab", tab);
    }

    // ---- sections ----
    private View rail() {
        LinearLayout rail = new LinearLayout(this);
        rail.setOrientation(LinearLayout.VERTICAL);
        rail.setGravity(Gravity.CENTER_HORIZONTAL);
        rail.setPadding(px(9), px(16), px(9), px(12));
        rail.setBackgroundColor(0xd9070d30);
        rail.setClipChildren(false);
        ImageView agency = new ImageView(this);
        agency.setImageBitmap(GameArt.load(this, GameArt.AGENCY));
        rail.addView(agency, px(74), px(54));
        for (int i = 0; i < TAB_NAMES.length; i++) {
            final int index = i;
            LinearLayout view = new LinearLayout(this);
            view.setId(View.generateViewId());
            view.setOrientation(LinearLayout.VERTICAL);
            view.setGravity(Gravity.CENTER);
            view.addView(new Glyph(this, TAB_ICONS[i], Panel.TEXT), px(38), px(34));
            TextView name = text(getString(TAB_NAMES[i]), 13, Panel.TEXT);
            name.setTypeface(Typeface.DEFAULT_BOLD);
            name.setGravity(Gravity.CENTER);
            view.addView(name);
            pressable(view, () -> open(index));
            LinearLayout.LayoutParams place = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1);
            place.topMargin = px(10);
            rail.addView(view, place);
            tabs.add(view);
            // Right always goes in, never to whatever is nearest.
            view.setOnKeyListener((v, code, event) -> {
                if (code != KeyEvent.KEYCODE_DPAD_RIGHT) return false;
                if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0) open(index);
                return true;
            });
        }
        tabs.get(0).setNextFocusUpId(tabs.get(0).getId());
        tabs.get(tabs.size() - 1).setNextFocusDownId(tabs.get(tabs.size() - 1).getId());
        return rail;
    }

    private void show(int index, boolean animate) {
        tab = index;
        page.removeAllViews();
        for (int i = 0; i < tabs.size(); i++) {
            View view = tabs.get(i);
            view.setSelected(i == index);
            view.setBackground(states(i == index ? Panel.lit(dp) : Panel.row(dp), i == index, i == index));
        }
        dim.animate().alpha(index == 0 ? 0f : 1f).setDuration(animate ? 250 : 0);
        View content = index == 0 ? home() : index == ACHIEVEMENTS_TAB ? achievements() : list(TAB_CHOICES[index]);
        page.addView(content, fill());
        if (!animate) return;
        content.setAlpha(0f);
        content.setTranslationX(px(28));
        content.animate().alpha(1f).translationX(0f).setDuration(380).setInterpolator(new PathInterpolator(0.22f, 1f, 0.36f, 1f));
    }

    /** Where left and right go from a view of the open section; itself means nowhere. */
    private static void sideways(View view, int left, int right) {
        view.setNextFocusLeftId(left);
        view.setNextFocusRightId(right);
    }

    private View home() {
        LinearLayout column = new LinearLayout(this);
        column.setOrientation(LinearLayout.VERTICAL);
        column.setClipChildren(false);
        column.setClipToPadding(false);
        column.setPadding(px(28), px(TOP), px(28), px(22));

        Bitmap picture = GameArt.load(this, GameArt.LOGO);
        if (picture != null) {
            ImageView logo = new ImageView(this);
            logo.setImageBitmap(picture);
            logo.setScaleType(ImageView.ScaleType.FIT_START);
            logo.setContentDescription("Crackdown");
            column.addView(logo, new LinearLayout.LayoutParams(px(370), 0, 1));
        } else {
            TextView logo = text("CRACKDOWN", 54, Panel.TEXT);
            logo.setTypeface(Typeface.create("sans-serif-condensed", Typeface.BOLD));
            logo.setGravity(Gravity.CENTER_VERTICAL);
            column.addView(logo, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, 0, 1));
        }

        LinearLayout play = new LinearLayout(this);
        play.setGravity(Gravity.CENTER);
        play.addView(new Glyph(this, "play", Panel.TEXT), px(34), px(34));
        TextView name = text(getString(GameActivity.installed(this) ? R.string.play : R.string.install), 22, Panel.TEXT);
        name.setTypeface(Typeface.DEFAULT_BOLD);
        name.setAllCaps(true);
        name.setPadding(px(8), 0, px(14), 0);
        play.addView(name);
        pressable(play, this::play);
        play.setBackground(states(Panel.play(dp), true, true));
        play.setId(View.generateViewId());
        play.setFocusedByDefault(true);
        play.setNextFocusUpId(play.getId());
        sideways(play, tabs.get(0).getId(), play.getId());
        LinearLayout.LayoutParams place = new LinearLayout.LayoutParams(px(290), px(60));
        place.leftMargin = px(40);
        place.topMargin = px(6);
        place.bottomMargin = px(24);
        column.addView(play, place);

        LinearLayout cards = new LinearLayout(this);
        cards.setClipChildren(false);
        List<View> all = new ArrayList<>();
        for (Object[] profile : PROFILES) {
            LinearLayout card = new LinearLayout(this);
            card.setOrientation(LinearLayout.VERTICAL);
            card.setGravity(Gravity.CENTER_VERTICAL);
            card.setPadding(px(18), 0, px(12), 0);
            TextView title = text(getString((Integer) profile[0]), 18, Panel.TEXT);
            title.setTypeface(Typeface.DEFAULT_BOLD);
            card.addView(title);
            card.addView(text(RESOLUTION.name(this, RESOLUTION.index((String) profile[1])) + ", " + profile[2] + " fps", 15, Panel.TEXT));
            pressable(card, () -> {
                settings.set(RESOLUTION.key, (String) profile[1]);
                settings.set(FRAME_RATE.key, (String) profile[2]);
                paintProfiles(all);
            });
            LinearLayout.LayoutParams share = new LinearLayout.LayoutParams(0, px(74), 1);
            if (!all.isEmpty()) share.leftMargin = px(12);
            cards.addView(card, share);
            card.setId(View.generateViewId());
            card.setNextFocusUpId(play.getId());
            card.setNextFocusDownId(card.getId());
            all.add(card);
        }
        for (int i = 0; i < all.size(); i++) {
            sideways(all.get(i), (i == 0 ? tabs.get(0) : all.get(i - 1)).getId(), all.get(Math.min(i + 1, all.size() - 1)).getId());
        }
        play.setNextFocusDownId(all.get(0).getId());
        paintProfiles(all);
        column.addView(cards);
        return column;
    }

    private void paintProfiles(List<View> cards) {
        for (int i = 0; i < cards.size(); i++) {
            boolean chosen = PROFILES[i][1].equals(settings.get(RESOLUTION.key, RESOLUTION.shipped))
                    && PROFILES[i][2].equals(settings.get(FRAME_RATE.key, FRAME_RATE.shipped));
            cards.get(i).setSelected(chosen);
            cards.get(i).setBackground(states(chosen ? Panel.play(dp) : Panel.window(dp), chosen, true));
        }
    }

    private View list(Choice[] choices) {
        LinearLayout rows = rows();
        for (Choice choice : choices) rows.addView(row(choice), rowPlace(52));
        if (tab == GAME_TAB) {
            rows.addView(action(R.string.game_files, GameActivity.installed(this), this::askGame), rowPlace(52));
            rows.addView(action(R.string.four_play, Installer.packInstalled(this), this::askPack), rowPlace(52));
            rows.addView(text(getString(R.string.credits), 13, Panel.QUIET));
        }
        return scrolling(rows, null);
    }

    private LinearLayout rows() {
        LinearLayout rows = new LinearLayout(this);
        rows.setOrientation(LinearLayout.VERTICAL);
        rows.setClipChildren(false);
        rows.setClipToPadding(false);
        rows.setPadding(px(14), px(12), px(14), px(6));
        return rows;
    }

    /** The window around the rows of a section, with an optional line above them. */
    private View scrolling(LinearLayout rows, View above) {
        LinearLayout column = new LinearLayout(this);
        column.setOrientation(LinearLayout.VERTICAL);
        column.setPadding(px(28), px(TOP), px(28), px(18));
        if (above != null) column.addView(above);
        View first = null, last = null;
        for (int i = 0; i < rows.getChildCount(); i++) {
            if (!rows.getChildAt(i).isFocusable()) continue;
            last = rows.getChildAt(i);
            if (first == null) first = last;
        }
        if (first != null) {
            first.setFocusedByDefault(true);
            first.setNextFocusUpId(first.getId());
            last.setNextFocusDownId(last.getId());
        }
        ScrollView scroll = new ScrollView(this);
        scroll.setVerticalScrollBarEnabled(false);
        scroll.setFocusable(false);
        scroll.setBackground(Panel.window(dp));
        scroll.setPadding(0, px(3), 0, px(3));
        scroll.addView(rows);
        column.addView(scroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return column;
    }

    /** A row of the open section: takes the cursor, left goes back to the rail. */
    private LinearLayout plate() {
        LinearLayout row = new LinearLayout(this);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(px(18), 0, px(6), 0);
        row.setBackground(states(Panel.row(dp), false, true));
        row.setId(View.generateViewId());
        row.setFocusable(true);
        sideways(row, tabs.get(tab).getId(), row.getId());
        return row;
    }

    private View action(int label, boolean installed, Runnable run) {
        LinearLayout row = plate();
        row.addView(text(getString(label), 17, Panel.TEXT), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        TextView state = text(getString(installed ? R.string.installed : R.string.to_install), 16, installed ? Panel.QUIET : Panel.TEXT);
        state.setTypeface(Typeface.DEFAULT_BOLD);
        state.setPadding(px(13), 0, px(13), 0);
        row.addView(state);
        row.setOnClickListener(v -> run.run());
        return row;
    }

    private View achievements() {
        List<Achievements.Entry> entries = Achievements.load(this);
        LinearLayout rows = rows();
        if (entries.isEmpty()) {
            TextView none = text(getString(R.string.no_achievements), 17, Panel.TEXT);
            none.setPadding(px(4), px(6), px(4), px(12));
            rows.addView(none);
            return scrolling(rows, null);
        }
        int done = 0, earned = 0, total = 0;
        for (Achievements.Entry entry : entries) {
            total += entry.points;
            if (entry.unlocked) {
                done++;
                earned += entry.points;
            }
            rows.addView(achievement(entry), rowPlace(62));
        }
        TextView sum = text(getString(R.string.achievement_sum, done, entries.size(), earned, total), 17, Panel.TEXT);
        sum.setTypeface(Typeface.DEFAULT_BOLD);
        sum.setPadding(px(4), 0, 0, px(8));
        return scrolling(rows, sum);
    }

    private View achievement(Achievements.Entry entry) {
        LinearLayout row = plate();
        row.setPadding(px(10), 0, px(18), 0);
        ImageView icon = new ImageView(this);
        icon.setImageBitmap(entry.secret ? null : entry.picture());
        icon.setAlpha(entry.unlocked ? 1f : 0.35f);
        row.addView(icon, px(46), px(46));
        LinearLayout words = new LinearLayout(this);
        words.setOrientation(LinearLayout.VERTICAL);
        words.setPadding(px(14), 0, px(14), 0);
        TextView name = text(entry.secret ? getString(R.string.secret) : entry.name, 17, entry.unlocked ? Panel.TEXT : Panel.QUIET);
        name.setTypeface(Typeface.DEFAULT_BOLD);
        words.addView(name);
        if (!entry.text.isEmpty()) {
            TextView text = text(entry.text, 13, Panel.QUIET);
            text.setEllipsize(android.text.TextUtils.TruncateAt.END);
            words.addView(text);
        }
        row.addView(words, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        row.addView(text(entry.points + " G", 17, entry.unlocked ? Panel.LIGHT : Panel.QUIET));
        return row;
    }

    private LinearLayout.LayoutParams rowPlace(int height) {
        LinearLayout.LayoutParams place = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, px(height));
        place.bottomMargin = px(7);
        return place;
    }

    private View row(Choice choice) {
        LinearLayout row = plate();
        row.addView(text(getString(choice.label), 17, Panel.TEXT), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        TextView[] options = new TextView[choice.values.length];
        boolean[] editing = {false};
        java.util.function.IntConsumer pick = index -> {
            for (int i = 0; i < options.length; i++) {
                options[i].setBackground(i != index ? null : editing[0] ? Panel.lit(dp).focused(true) : Panel.lit(dp));
                options[i].setTextColor(i == index ? Panel.TEXT : Panel.QUIET);
            }
            row.setContentDescription(getString(choice.label) + ": " + choice.name(this, index));
        };
        java.util.function.IntConsumer choose = index -> {
            settings.set(choice.key, choice.values[index]);
            pick.accept(index);
        };
        for (int i = 0; i < options.length; i++) {
            final int index = i;
            TextView option = options[i] = text(choice.name(this, i), 16, Panel.QUIET);
            option.setTypeface(Typeface.DEFAULT_BOLD);
            option.setGravity(Gravity.CENTER);
            option.setMinWidth(px(58));
            option.setPadding(px(13), 0, px(13), 0);
            option.setOnClickListener(v -> choose.accept(index));
            option.setFocusable(false);  // the row holds the focus
            row.addView(option, ViewGroup.LayoutParams.WRAP_CONTENT, px(40));
        }
        java.util.function.Consumer<Boolean> edit = on -> {
            int before = now(choice);
            editing[0] = on;
            cancelEdit = on ? () -> choose.accept(before) : null;
            // The ring moves from the row to its value.
            row.setBackground(on ? Panel.row(dp) : states(Panel.row(dp), false, true));
            pick.accept(before);
        };
        row.setOnClickListener(v -> {
            if (editing[0]) edit.accept(false);
            else if (options.length > 2 && !v.isInTouchMode()) edit.accept(true);
            else choose.accept((now(choice) + 1) % options.length);  // two values: nothing to choose from
        });
        row.setOnFocusChangeListener((v, focused) -> { if (!focused && editing[0]) edit.accept(false); });
        row.setOnKeyListener((v, code, event) -> {
            if (!editing[0]) return false;
            boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
            if (code == KeyEvent.KEYCODE_BACK || code == KeyEvent.KEYCODE_BUTTON_B) {
                if (down) return true;
                cancelEdit.run();
                edit.accept(false);
                return true;
            }
            if (code != KeyEvent.KEYCODE_DPAD_LEFT && code != KeyEvent.KEYCODE_DPAD_RIGHT) return false;
            int next = now(choice) + (code == KeyEvent.KEYCODE_DPAD_LEFT ? -1 : 1);
            if (down && next >= 0 && next < options.length) choose.accept(next);
            return true;
        });
        pick.accept(now(choice));
        return row;
    }

    private int now(Choice choice) { return choice.index(settings.get(choice.key, choice.shipped)); }

    // ---- playing ----
    private void play() {
        if (!GameActivity.installed(this)) pick(PICK_GAME);
        else prepare(this::start);
    }

    /** What the game needs from this device: its graphics and its library. An update of the app may ask for them again. */
    private void prepare(Runnable then) {
        if (Installer.shadersReady(this)) buildGame(then);
        else buildShaders(() -> buildGame(then));
    }

    private void start() { startActivity(new Intent(this, GameActivity.class)); }

    /** Converts the game's shaders for the native renderer. Without them the game still runs, with the emulated GPU. */
    private void buildShaders(Runnable then) {
        working(true);
        sheet(getString(R.string.preparing), 0, null, R.string.cancel);
        Sheet shown = sheet;
        Installer.buildShaders(this, (done, total) -> {
            runOnUiThread(() -> shown.message.setText(getString(R.string.preparing_progress, 100 * done / total)));
            return !shown.closed;
        }, code -> {
            if (finished()) return;
            if (code == Installer.OK) then.run();
            else if (code == Installer.CANCELLED) recreate();  // the next "Play" tries again
            else sheet(getString(R.string.preparing_failed), R.string.go_on, then, R.string.cancel);
        });
    }

    private void buildGame(Runnable then) {
        if (GameBuilder.ready(this)) {
            then.run();
            return;
        }
        working(true);
        sheet(getString(R.string.building, 0), 0, null, R.string.cancel);
        Sheet shown = sheet;
        int[] last = {0};
        Installer.buildGame(this, (done, total) -> {
            if (done != last[0]) runOnUiThread(() -> shown.message.setText(getString(R.string.building, done)));
            last[0] = (int) done;
            return !shown.closed;
        }, code -> {
            if (finished()) return;
            if (code == Installer.OK) then.run();
            else if (code == Installer.CANCELLED) recreate();
            else sheet(getString(code == Installer.FAILED ? R.string.build_failed : PROBLEMS[code]), R.string.ok, this::recreate, 0);
        });
    }

    /** Long work keeps the screen on, and goes on if the player leaves the app. */
    private void working(boolean on) {
        Intent service = new Intent(this, WorkService.class);
        if (on) {
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            startService(service);
        } else {
            getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            stopService(service);
        }
    }

    /** Closes the window of the work that just ended. Returns whether the screen is gone too. */
    private boolean finished() {
        working(false);
        if (isDestroyed()) return true;
        if (sheet != null) sheet.close();
        return false;
    }

    // ---- installing ----
    private void askGame() {
        if (!GameActivity.installed(this)) pick(PICK_GAME);
        else sheet(getString(R.string.reinstall_question), R.string.choose_file, () -> pick(PICK_GAME), R.string.cancel);
    }

    private void askPack() {
        if (!Installer.packInstalled(this)) pick(PICK_PACK);
        else sheet(getString(R.string.remove_question), R.string.remove, () -> {
            sheet(getString(R.string.removing), 0, null, 0);
            Installer.removePack(this, this::installed);
        }, R.string.cancel);
    }

    private void pick(int what) {
        picking = true;
        startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), what);
    }

    @Override protected void onActivityResult(int what, int result, Intent data) {
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        working(true);
        sheet(getString(R.string.installing), 0, null, R.string.cancel);
        Sheet shown = sheet;
        long[] last = {0};
        Installer.install(this, data.getData(), what == PICK_PACK, (done, total) -> {
            long now = android.os.SystemClock.uptimeMillis();
            if (total > 0 && now - last[0] > 200) {
                last[0] = now;
                runOnUiThread(() -> shown.progress(done, total));
            }
            return !shown.closed;
        }, code -> {
            if (code != Installer.OK || what != PICK_GAME) installed(code);
            else if (!finished()) prepare(this::recreate);  // the pictures of the menu come from the game's files
        });
    }

    private void installed(int code) {
        if (finished()) return;
        if (code == Installer.OK) recreate();
        else if (code != Installer.CANCELLED) sheet(getString(PROBLEMS[code]), 0, null, R.string.ok);
    }

    /** A question or a running copy over the whole screen. Without {@code yes} there is only the button that closes it. */
    private void sheet(String message, int yes, Runnable run, int no) {
        if (sheet != null) sheet.close();
        View before = getCurrentFocus();
        sheet = new Sheet(message, yes, run, no);
        sheet.before = before;
        behind(ViewGroup.FOCUS_BLOCK_DESCENDANTS);  // the cursor stays in the window
        root.addView(sheet, fill());
        sheet.requestFocus();
    }

    private void behind(int focus) {
        page.setDescendantFocusability(focus);
        ((ViewGroup) tabs.get(0).getParent()).setDescendantFocusability(focus);
    }

    private final class Sheet extends FrameLayout {
        private final TextView message;
        private final String title;
        final boolean closable;
        View before;  // where the cursor goes back to
        volatile boolean closed;

        Sheet(String title, int yes, Runnable run, int no) {
            super(MainActivity.this);
            this.title = title;
            closable = no != 0;
            setBackgroundColor(0xd9050922);
            setClickable(true);  // nothing behind it takes the finger
            setFocusable(false);  // a clickable view takes the cursor by itself
            LinearLayout box = new LinearLayout(getContext());
            box.setOrientation(LinearLayout.VERTICAL);
            box.setBackground(Panel.window(dp));
            box.setPadding(px(28), px(24), px(28), px(24));
            message = text(title, 18, Panel.TEXT);
            message.setSingleLine(false);
            box.addView(message, px(440), ViewGroup.LayoutParams.WRAP_CONTENT);
            LinearLayout buttons = new LinearLayout(getContext());
            buttons.setPadding(0, px(20), 0, 0);
            View first = yes == 0 ? null : button(yes, () -> { close(); run.run(); });
            View second = no == 0 ? null : button(no, this::close);
            if (first != null) buttons.addView(first, px(200), px(50));
            if (second != null) {
                LinearLayout.LayoutParams place = new LinearLayout.LayoutParams(px(200), px(50));
                place.leftMargin = first == null ? 0 : px(16);
                buttons.addView(second, place);
                View left = first == null ? second : first;
                around(left, left, second);
                if (first != null) around(second, first, second);
            }
            box.addView(buttons);
            addView(box, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        }

        private void around(View view, View left, View right) {
            sideways(view, left.getId(), right.getId());
            view.setNextFocusUpId(view.getId());
            view.setNextFocusDownId(view.getId());
        }

        private View button(int label, Runnable run) {
            TextView view = text(getString(label), 17, Panel.TEXT);
            view.setTypeface(Typeface.DEFAULT_BOLD);
            view.setGravity(Gravity.CENTER);
            view.setId(View.generateViewId());
            view.setBackground(states(Panel.play(dp), true, true));
            pressable(view, run);
            return view;
        }

        void progress(long done, long total) {
            message.setText(getString(R.string.progress, title, 100 * done / total, done / 1e9, total / 1e9));
        }

        void close() {
            if (closed) return;
            closed = true;
            root.removeView(this);
            sheet = null;
            behind(ViewGroup.FOCUS_BEFORE_DESCENDANTS);
            if (before == null || !before.requestFocus()) enter();
        }
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int code = event.getKeyCode();
        boolean press = event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0;
        if (sheet != null) {
            if (code == KeyEvent.KEYCODE_BACK || code == KeyEvent.KEYCODE_BUTTON_B) {
                if (press && sheet.closable) sheet.close();
                return true;
            }
            boolean ours = code == KeyEvent.KEYCODE_BUTTON_START || code == KeyEvent.KEYCODE_BUTTON_L1 || code == KeyEvent.KEYCODE_BUTTON_R1;
            return ours || super.dispatchKeyEvent(event);
        }
        switch (code) {
            case KeyEvent.KEYCODE_BUTTON_START:
                if (event.getAction() == KeyEvent.ACTION_UP) play();
                return true;
            case KeyEvent.KEYCODE_BUTTON_L1:
            case KeyEvent.KEYCODE_BUTTON_R1:
                if (press) open(Math.floorMod(tab + (code == KeyEvent.KEYCODE_BUTTON_L1 ? -1 : 1), tabs.size()));
                return true;
            case KeyEvent.KEYCODE_BACK:
            case KeyEvent.KEYCODE_BUTTON_B:
                if (cancelEdit != null || tab == 0) break;  // an open setting closes first
                if (press) open(0);
                return true;
            default: break;
        }
        return super.dispatchKeyEvent(event);
    }

    private void open(int index) {
        if (index != tab) show(index, true);
        enter();
    }

    /** The cursor goes to Play or to the first setting. */
    private void enter() { page.restoreDefaultFocus(); }

    // ---- pieces ----
    /** The plate and the same plate under the cursor or the finger. {@code shown}: also drawn while nothing happens. */
    private StateListDrawable states(Panel plate, boolean chosen, boolean shown) {
        StateListDrawable states = new StateListDrawable();
        states.addState(new int[] {android.R.attr.state_focused}, plate.focused(chosen));
        states.addState(new int[] {android.R.attr.state_pressed}, plate.focused(chosen));
        if (shown) states.addState(new int[0], plate);
        return states;
    }

    private void pressable(View view, Runnable run) {
        view.setFocusable(true);
        view.setOnClickListener(v -> run.run());
        view.setOnTouchListener((v, event) -> {
            int action = event.getActionMasked();
            if (action == MotionEvent.ACTION_DOWN) v.animate().scaleX(0.97f).scaleY(0.97f).setDuration(80);
            else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
                v.animate().scaleX(1f).scaleY(1f).setDuration(250);
            }
            return false;
        });
    }

    private TextView text(String text, int size, int color) {
        TextView view = new TextView(this);
        view.setText(text);
        view.setTextSize(size);
        view.setTextColor(color);
        view.setSingleLine(true);
        return view;
    }

    private static FrameLayout.LayoutParams fill() {
        return new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
    }

    private int px(int value) { return Math.round(value * dp); }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused) return;
        getWindow().setDecorFitsSystemWindows(false);
        WindowInsetsController bars = getWindow().getInsetsController();
        if (bars == null) return;
        bars.hide(WindowInsets.Type.systemBars());
        bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
    }

    @Override protected void onDestroy() {
        if (sheet != null) sheet.closed = true;  // stops a running copy
        super.onDestroy();
    }

    @Override protected void onRestart() {
        super.onRestart();
        // The quick menu may have changed a setting. Not while a file is chosen or copied: that needs this very screen.
        if (!picking && sheet == null) recreate();
        picking = false;
    }
}
