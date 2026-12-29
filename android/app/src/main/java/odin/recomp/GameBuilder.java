package odin.recomp;

import android.app.ActivityManager;
import android.content.Context;
import android.os.Build;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.MessageDigest;
import java.util.*;
import java.util.concurrent.*;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Builds libmain.so on the device, from the player's own copy of the game: the recompiler turns default.xex into C++,
 * clang compiles it and lld links it with game.o, the part written by hand. The result never leaves the app's storage.
 */
final class GameBuilder {
    static final class Cancelled extends IOException {}

    static final class NoSpace extends IOException {}

    static final class OtherEdition extends IOException {}

    private static final String[] LIBRARIES = {"rexapp", "rexbase", "rexfilesystem", "rexhid", "rexkernel", "rexppc", "rexui",
            "rexxam", "rexxbdm", "SDL3", "c++_shared"};

    // The only edition the hooks and the added functions are for.
    private static final String GAME_SHA256 = "7aaa7a8920d1c3c737e58cf583debafe6013be0a96bec3ec136e5de7e3377e5a";
    private static final String TARGET = "--target=aarch64-linux-android33";

    private final Context context;
    private final Installer.Progress progress;
    private final File work, tools;

    GameBuilder(Context context, Installer.Progress progress) {
        this.context = context;
        this.progress = progress;
        work = new File(context.getFilesDir(), "build");
        tools = new File(context.getApplicationInfo().nativeLibraryDir);
    }

    static File library(Context context) { return new File(context.getFilesDir(), "engine/libmain.so"); }
    private static File stamp(Context context) { return new File(context.getFilesDir(), "engine/version"); }

    /** Whether the library was built by this version of the app. */
    static boolean ready(Context context) {
        try {
            return library(context).isFile() && read(stamp(context)).equals(version(context));
        } catch (IOException error) { return false; }
    }

    private static String version(Context context) throws IOException {
        try (InputStream in = context.getAssets().open("builder.version")) { return text(in); }
    }

    void build(File game) throws Exception {
        File xex = new File(game, "Default.xex");
        if (!xex.exists()) xex = new File(game, "default.xex");
        if (!sha256(xex).equals(GAME_SHA256)) throw new OtherEdition();
        delete(work);
        if (work.getParentFile().getUsableSpace() < 1_500_000_000L) throw new NoSpace();
        try {
            unpack();
            update(4);
            build(xex.getPath());
        } finally {
            delete(work);
        }
    }

    private void build(String xex) throws Exception {
        ExecutorService pool = Executors.newFixedThreadPool(jobs());
        try {
            // 1. The game as C++.
            List<Future<?>> steps = new ArrayList<>();
            steps.add(pool.submit(() -> { recompile(xex); return null; }));
            await(steps, 4, 8);

            tabulate(new File(work, "code/crackdown_register.cpp").toPath());

            // 2. The objects, the largest first: the last ones then end together.
            File header = new File(work, "game.pch"), objects = new File(work, "objects");
            compile("-x", "c++-header", "inc/crackdown_guest_pch.h", "-o", header.getPath());
            if (!objects.mkdir()) throw new IOException("Cannot create " + objects);
            File[] units = new File(work, "code").listFiles((dir, name) -> name.endsWith(".cpp"));
            if (units == null || units.length == 0) throw new IOException("No generated code");
            Arrays.sort(units, (a, b) -> Long.compare(b.length(), a.length()));
            List<String> link = new ArrayList<>();
            steps.clear();
            for (File unit : units) {
                String object = new File(objects, unit.getName() + ".o").getPath();
                link.add(object);
                steps.add(pool.submit(() -> {
                    compile("-include-pch", header.getPath(), "-c", unit.getPath(), "-o", object);
                    return null;
                }));
            }
            await(steps, 9, 98);
            link(link);
            update(100);
        } finally {
            pool.shutdownNow();  // the interruption also ends the programs (see run)
            pool.awaitTermination(10, TimeUnit.SECONDS);
        }
    }

    private void update(int percent) throws Cancelled {
        if (!progress.at(percent, 100)) throw new Cancelled();
    }

    /** The recompiler registers the 41000 functions with a call each, which keeps clang busy for minutes: a table instead. */
    private static void tabulate(Path file) throws IOException {
        String call = "  registrar->SetFunction(", start = "  static constexpr struct { u32 address; PPCFunc* function; } kFunctions[] = {";
        List<String> out = new ArrayList<>();
        boolean open = false;
        for (String line : Files.readAllLines(file)) {
            boolean entry = line.startsWith(call) && line.endsWith(");");
            if (entry && !open) out.add(start);
            if (!entry && open) out.add("  };\n  for (const auto& entry : kFunctions) registrar->SetFunction(entry.address, entry.function);");
            open = entry;
            out.add(entry ? "    {" + line.substring(call.length(), line.length() - 2) + "}," : line);
        }
        Files.write(file, out);
    }

    /** One clang per core, but no more than the memory can hold: each takes up to 700 MB. */
    private int jobs() {
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        context.getSystemService(ActivityManager.class).getMemoryInfo(memory);
        return (int) Math.max(2, Math.min(Runtime.getRuntime().availableProcessors(), memory.totalMem / 1_200_000_000L));
    }

    private void await(List<Future<?>> steps, int from, int to) throws Exception {
        for (int done = 0; done < steps.size(); Thread.sleep(200)) {
            done = 0;
            for (Future<?> step : steps) if (step.isDone()) {
                try { step.get(); }
                catch (ExecutionException error) { throw error.getCause() instanceof Exception ? (Exception) error.getCause() : error; }
                done++;
            }
            update(from + (to - from) * done / steps.size());
        }
    }

    private void recompile(String xex) throws Exception {
        String root = new File(xex).getParent();
        Files.write(new File(work, "game.toml").toPath(), ("[project]\nname = \"crackdown\"\nsdk_version = \"0.15.0\"\n"
                + "game_root = \"" + root + "\"\n[entrypoint]\nfile_path = \"" + xex + "\"\nout_directory_path = \"code\"\n"
                + "includes = [\"recompile/overrides.toml\", \"recompile/discovered-functions.toml\"]\n"
                + "setjmp_address = 0x82AC2330\nlongjmp_address = 0x82AC1CA0\n").getBytes(StandardCharsets.UTF_8));
        run("librexglue_tool.so", "codegen", "game.toml");
    }

    private void compile(String... arguments) throws Exception {
        // The same options as the code written by hand (game/CMakeLists.txt); the defines are also in pack.py.
        List<String> command = new ArrayList<>(Arrays.asList("--driver-mode=g++", TARGET, "-std=gnu++23", "-O3", "-fPIC",
                "-fvisibility=hidden", "-march=armv8.2-a", "-mtune=oryon-1", "-ffp-contract=off", "-ffunction-sections",
                "-DNDEBUG", "-DREX_PHYSICAL_OFFSET_IN_CODE=0", "-DIMGUI_USER_CONFIG=\"rex/ui/imgui_config.h\"", "-w", "-nostdinc",
                "-isystem", "sys/c++/v1", "-isystem", "clang", "-isystem", "sys/aarch64-linux-android", "-isystem", "sys",
                "-Iinc", "-Iinc/simde", "-Icode"));
        command.addAll(Arrays.asList(arguments));
        run("libclang_tool.so", command.toArray(new String[0]));
    }

    private void link(List<String> objects) throws Exception {
        File library = library(context), made = new File(work, "libmain.so");
        List<String> command = new ArrayList<>(Arrays.asList("-flavor", "gnu", "-m", "aarch64linux", "-shared", "-soname", "libmain.so",
                "-z", "now", "-z", "relro", "-z", "max-page-size=16384", "--hash-style=gnu", "--build-id", "--gc-sections", "--strip-all", "-Bsymbolic-functions",
                "--no-undefined", "-o", made.getPath(), "link/crtbegin_so.o", "link/game.o"));
        command.addAll(objects);
        for (String name : LIBRARIES) command.add(new File(tools, "lib" + name + ".so").getPath());
        command.addAll(Arrays.asList("link/libclang_rt.builtins-aarch64-android.a", "link/libunwind.a", "link/libandroid.so",
                "link/liblog.so", "link/libm.so", "link/libdl.so", "link/libc.so", "link/crtend_so.o"));
        run("liblld_tool.so", command.toArray(new String[0]));
        if (!made.setReadOnly()) throw new IOException("Cannot protect " + made);  // newer Androids only load read-only code
        File parent = library.getParentFile();
        if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("Cannot create " + parent);
        Files.deleteIfExists(stamp(context).toPath());
        Files.move(made.toPath(), library.toPath(), StandardCopyOption.REPLACE_EXISTING);
        Files.write(stamp(context).toPath(), version(context).getBytes(StandardCharsets.UTF_8));
    }

    /** Runs one of the programs the app carries as libraries: Android only lets an app run files from there. */
    private void run(String tool, String... arguments) throws Exception {
        List<String> command = new ArrayList<>(Collections.singletonList(new File(tools, tool).getPath()));
        command.addAll(Arrays.asList(arguments));
        File log = File.createTempFile("log", ".txt", work);
        ProcessBuilder builder = new ProcessBuilder(command).directory(work).redirectErrorStream(true).redirectOutput(log);
        builder.environment().put("LD_LIBRARY_PATH", new File(work, "lib") + ":" + tools);
        builder.environment().put("HOME", work.getPath());
        builder.environment().put("TMPDIR", work.getPath());
        Process process = builder.start();
        try {
            int code = process.waitFor();
            if (code == 0) return;
            String output = read(log);
            android.util.Log.e("GameBuilder", tool + " returned " + code + "\n" + output.substring(Math.max(0, output.length() - 3500)));
            throw new IOException(tool.replaceAll("^lib|_tool.so$", "") + " (" + code + ") " + firstError(output));
        } finally {
            process.destroyForcibly();
            Files.deleteIfExists(log.toPath());
        }
    }

    private static String firstError(String output) {
        for (String line : output.split("\n")) if (line.contains("error:") || line.contains("Failed")) return line.trim();
        return "";
    }

    private void unpack() throws IOException {
        byte[] buffer = new byte[256 * 1024];
        String root = work.getCanonicalPath() + "/";
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(context.getAssets().open("builder.zip"), 1 << 16))) {
            for (ZipEntry entry; (entry = zip.getNextEntry()) != null; ) {
                File file = new File(work, entry.getName());
                if (!file.getCanonicalPath().startsWith(root)) throw new IOException("Invalid path " + entry.getName());
                if (entry.isDirectory()) continue;
                update(1);
                File parent = file.getParentFile();
                if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("Cannot create " + parent);
                try (OutputStream out = new FileOutputStream(file)) { for (int n; (n = zip.read(buffer)) != -1; ) out.write(buffer, 0, n); }
            }
        }
    }

    private static String sha256(File file) throws Exception {
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        byte[] buffer = new byte[256 * 1024];
        try (InputStream in = new FileInputStream(file)) { for (int n; (n = in.read(buffer)) != -1; ) digest.update(buffer, 0, n); }
        StringBuilder text = new StringBuilder();
        for (byte b : digest.digest()) text.append(String.format("%02x", b));
        return text.toString();
    }

    private static String text(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buffer = new byte[8192];
        for (int n; (n = in.read(buffer)) != -1; ) out.write(buffer, 0, n);
        return out.toString("UTF-8").trim();
    }
    private static String read(File file) throws IOException { try (InputStream in = new FileInputStream(file)) { return text(in); } }

    static void delete(File file) throws IOException {
        if (!Files.exists(file.toPath(), LinkOption.NOFOLLOW_LINKS)) return;
        try (java.util.stream.Stream<Path> tree = Files.walk(file.toPath())) {
            for (Object path : tree.sorted(Comparator.reverseOrder()).toArray()) Files.deleteIfExists((Path) path);
        }
    }
}
