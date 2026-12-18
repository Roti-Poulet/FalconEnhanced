// The game's own noise, sampled (a development tool, not part of the game, and not built by CMake).
//
// With no Minecraft client jar on this machine the 26.3 *server* jar is the oracle: it has the same worldgen classes
// (net.minecraft.world.level.levelgen.synth.NormalNoise and friends), so a noise's value - not just its statistics -
// can be compared with Falcon's `falcon_noise_stats` / `falcon_density_probe` output. This is what settled that the
// cave noises were never wrong (see the memory note project_falcon-terrain-compare.md).
//
//   jdk=/c/Program Files/Java/jdk-25/bin
//   $jdk/javac -cp "server-26.3.jar;<paper libraries>" -d classes tools/terrain/noise_oracle.java
//   $jdk/java -cp "classes;server-26.3.jar;<paper libraries>" NoiseOracle \
//       12345 minecraft:cave_cheese -8 0.8361300524356068 9 0.5,1,2,1,2,1,0,2,0  136 -23.333333333333332 -168
//
// where server-26.3.jar is META-INF/versions/26.3/server-26.3.jar of Paper's cache/mojang_26.3.jar and the libraries
// are that install's libraries/**/*.jar (fastutil, guava and datafixerupper are the ones it needs). The arguments
// after the noise are the xz/y scales a `minecraft:noise` density function applies, then x y z triples in the noise's
// own coordinates (so pass y * y_scale, not the block y). It prints NormalNoise.parityConfigString (the per-octave
// Perlin offsets and permutations, for comparing the construction itself) and then one value per triple.
//
// The parameters come from the game's data/minecraft/worldgen/noise/<name>.json: base_octave, base_amplitude,
// octave_count (the default is 1 when the file leaves it out) and amplitude_modifiers ("-" for none).
import net.minecraft.util.RandomSource;
import net.minecraft.world.level.levelgen.PositionalRandomFactory;
import net.minecraft.world.level.levelgen.XoroshiroRandomSource;
import net.minecraft.world.level.levelgen.synth.NormalNoise;
import net.minecraft.world.level.levelgen.synth.Noise;

public final class NoiseOracle {
    public static void main(String[] args) {
        long seed = Long.parseLong(args[0]);
        String key = args[1];
        int baseOctave = Integer.parseInt(args[2]);
        double baseAmplitude = Double.parseDouble(args[3]);
        int count = Integer.parseInt(args[4]);
        String mods = args[5];

        NormalNoise.Builder builder = NormalNoise.builder().setBaseOctave(baseOctave).setBaseAmplitude(baseAmplitude).setOctaveCount(count);
        if (!mods.equals("-")) {
            String[] parts = mods.split(",");
            for (int i = 0; i < parts.length; ++i) builder.setAmplitudeModifier(i, Double.parseDouble(parts[i]));
        }
        NormalNoise normalNoise = builder.build();

        PositionalRandomFactory factory = new XoroshiroRandomSource(seed).forkPositional();
        Noise noise = normalNoise.create(factory.fromHashOf(key));
        StringBuilder sb = new StringBuilder();
        normalNoise.parityConfigString(sb, factory.fromHashOf(key));
        System.out.println(sb);
        System.out.println("range " + normalNoise.range());

        for (int a = 6; a + 2 < args.length; a += 3) {
            double x = Double.parseDouble(args[a]);
            double y = Double.parseDouble(args[a + 1]);
            double z = Double.parseDouble(args[a + 2]);
            System.out.printf("get %s %s %s -> %.9f%n", args[a], args[a + 1], args[a + 2], noise.get(x, y, z));
        }
    }
}
