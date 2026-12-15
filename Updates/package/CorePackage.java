// JDK 17 source-mode utility. Only ever signs this fixed-format Core manifest.
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.KeyStore;
import java.security.MessageDigest;
import java.security.PrivateKey;
import java.security.PublicKey;
import java.security.Signature;
import java.security.interfaces.ECPublicKey;
import java.security.interfaces.RSAPublicKey;
import java.time.LocalDateTime;
import java.util.Arrays;
import java.util.Base64;
import java.util.HexFormat;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

import static java.nio.charset.StandardCharsets.US_ASCII;
import static java.nio.file.LinkOption.NOFOLLOW_LINKS;
import static java.nio.file.StandardCopyOption.*;

class CorePackage {
    private static final int MIB = 1024 * 1024;
    private static final List<String> FILES = List.of(
        "ghostgates", "ghostgates.sh", "ghostgateshook.so", "g3cap",
        "g3vidhook.so", "g3vid.sh", "ghostgates-avata-2.jpg"
    );

    private static String env(String name) {
        String value = System.getenv(name);
        if (value == null || value.isBlank()) throw new IllegalArgumentException("Missing " + name);
        return value;
    }

    private static void require(boolean condition, String why) {
        if (!condition) throw new IllegalArgumentException(why);
    }

    private static boolean validFile(String name, byte[] data) {
        if (name.endsWith(".sh")) {
            String script = new String(data, US_ASCII);
            return script.startsWith("#!/system/bin/sh\n") && !script.contains("\r") && !script.contains("\0");
        }
        if (name.endsWith(".jpg")) {
            int end = data.length - 1;
            return end >= 3 && data[0] == -1 && data[1] == (byte)0xd8 &&
                   data[end-1] == -1 && data[end] == (byte)0xd9;
        }
        ByteBuffer elf = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
        return data.length >= 64 && elf.getInt(0) == 0x464c457f && data[4] == 2 && data[5] == 1 &&
               data[6] == 1 && elf.getShort(18) == 183 &&
               (elf.getShort(16) == 3 || (elf.getShort(16) == 2 && !name.endsWith(".so")));
    }

    private static byte[] archive(Path root) throws IOException {
        for (String marker : List.of("Android/app/build.gradle.kts", "PC/package.json", "Goggles/src/ghostgates.c"))
            require(Files.isRegularFile(root.resolve(marker), NOFOLLOW_LINKS), "Missing Core build input " + marker);
        for (String dir : List.of("Android/app/src/addons", "PC/src/addons", "PC/electron/addons", "Goggles/src/addons"))
            require(Files.notExists(root.resolve(dir), NOFOLLOW_LINKS), "Refusing to sign a build containing " + dir);

        Path out = root.resolve("Goggles/out");
        require(Files.isDirectory(out, NOFOLLOW_LINKS), "Build the Core goggles programs first");
        ByteArrayOutputStream buffer = new ByteArrayOutputStream();
        long total = 0;
        try (ZipOutputStream zip = new ZipOutputStream(buffer)) {
            for (String name : FILES) {
                Path path = out.resolve(name);
                require(Files.isRegularFile(path, NOFOLLOW_LINKS), "Missing or unsafe file " + name);
                long size = Files.size(path);
                require(size > 0 && size <= 24L * MIB - total, "Invalid unpacked size for " + name);
                total += size;
                byte[] data = Files.readAllBytes(path);
                require(data.length == size && validFile(name, data), "Invalid goggles file " + name);
                ZipEntry entry = new ZipEntry(name);
                entry.setTimeLocal(LocalDateTime.of(2000, 1, 1, 0, 0));
                zip.putNextEntry(entry);
                zip.write(data);
                zip.closeEntry();
            }
        }
        require(buffer.size() <= 12 * MIB, "Core archive exceeds 12 MiB");
        return buffer.toByteArray();
    }

    private static void write(Path file, byte[] data) throws IOException {
        Path tmp = Files.createTempFile(file.getParent(), ".gg-", ".tmp");
        try {
            Files.write(tmp, data);
            Files.move(tmp, file, ATOMIC_MOVE, REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(tmp);
        }
    }

    private static void build(Path root, String version, Path out, Path pin) throws Exception {
        require(version.matches("(0|[1-9][0-9]*)\\.(0|[1-9][0-9]?)\\.(0|[1-9][0-9]?)"), "Expected major.minor.patch");
        require(!version.equals("0.0.0") && version.indexOf('.') <= 9, "Invalid Core version");
        byte[] zip = archive(root);
        String hash = HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(zip));
        String header = "GhostGates-Core-v1\n" + version + "\n" + zip.length + "\n" + hash + "\n";
        byte[] message = header.getBytes(US_ASCII);

        // Use the release job's existing Android credentials. No passwords on the command line.
        Path keystore = Path.of(env("GHOSTGATES_KEYSTORE")).toRealPath();
        String alias = env("GHOSTGATES_KEY_ALIAS");
        char[] storePass = env("GHOSTGATES_KEYSTORE_PASSWORD").toCharArray();
        char[] keyPass = env("GHOSTGATES_KEY_PASSWORD").toCharArray();
        PublicKey pub;
        PrivateKey key;
        try {
            KeyStore ks = KeyStore.getInstance(keystore.toFile(), storePass);
            require(ks.isKeyEntry(alias), "Missing signing key in release keystore");
            key = (PrivateKey)ks.getKey(alias, keyPass);
            pub = ks.getCertificate(alias).getPublicKey();
        } finally {
            Arrays.fill(storePass, '\0');
            Arrays.fill(keyPass, '\0');
        }
        String algorithm;
        if (pub instanceof RSAPublicKey rsa && rsa.getModulus().bitLength() >= 2048)
            algorithm = "SHA256withRSA";
        else if (pub instanceof ECPublicKey ec && ec.getParams().getOrder().bitLength() >= 256)
            algorithm = "SHA256withECDSA";
        else throw new IllegalArgumentException("Expected an RSA 2048+ or EC 256+ signing key");
        Signature signer = Signature.getInstance(algorithm);
        signer.initSign(key);
        signer.update(message);
        byte[] signature = signer.sign();
        signer.initVerify(pub);
        signer.update(message);
        require(signer.verify(signature), "Signing key and certificate do not match");
        String manifest = header + Base64.getEncoder().encodeToString(signature) + "\n";

        out = Files.createDirectories(out).toRealPath();
        pin = Files.createDirectories(pin.getParent()).toRealPath().resolve(pin.getFileName());
        require(!pin.startsWith(out) && !keystore.startsWith(out) && !pin.equals(keystore),
                "Keep the keystore and public key separate and outside the release directory");
        write(pin, pub.getEncoded()); // X.509 SubjectPublicKeyInfo, DER
        write(out.resolve("GhostGates-Core-Goggles-" + version + ".zip"), zip);
        write(out.resolve("core-update.txt"), manifest.getBytes(US_ASCII));
        System.out.println("Signed GhostGates Core " + version + " (" + zip.length + " bytes, " + algorithm + ")");
    }

    public static void main(String[] args) throws Exception {
        require(args.length == 4, "Usage: CorePackage.java ROOT VERSION OUT PUBLIC_KEY");
        build(Path.of(args[0]).toRealPath(), args[1], Path.of(args[2]), Path.of(args[3]).toAbsolutePath().normalize());
    }
}
