plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.kotlin.compose)
}

abstract class GeneratePalette : DefaultTask() {
    @get:InputFile
    @get:PathSensitive(PathSensitivity.NONE)
    abstract val darkTheme: RegularFileProperty

    @get:InputFile
    @get:PathSensitive(PathSensitivity.NONE)
    abstract val lightTheme: RegularFileProperty

    @get:OutputDirectory
    abstract val kotlinDir: DirectoryProperty

    @get:OutputDirectory
    abstract val resDir: DirectoryProperty

    private val roles = listOf(
        "window_background", "chrome_background", "chrome_text", "chrome_text_secondary",
        "surface_background", "surface_raised", "border", "accent",
        "text_primary", "text_secondary", "text_muted", "text_disabled",
        "row_highlight", "selection_fill",
        "diagnostic_error", "diagnostic_warning", "diagnostic_info", "diagnostic_hint",
    )

    private val terminalRoles = listOf(
        "terminal.foreground", "terminal.background", "terminal.selection",
        "search_match", "search_match_active", "terminal.cursor",
    ) + (0..15).map { "terminal.ansi$it" }

    private fun read(theme: File): Map<String, String> {
        val colours = theme.readLines()
            .map { it.trim() }
            .filter { it.isNotEmpty() && !it.startsWith("#") }
            .mapNotNull { line -> line.split(Regex("\\s+")).takeIf { it.size == 2 && it[1].startsWith("#") } }
            .associate { (role, hex) -> role to hex.removePrefix("#").lowercase() }
        val missing = (roles + terminalRoles).filterNot { it in colours }
        check(missing.isEmpty()) { "${theme.name} has no ${missing.joinToString()}" }
        return colours
    }

    private fun argb(hex: String): String {
        check(Regex("[0-9a-f]{6}([0-9a-f]{2})?").matches(hex)) { "not a colour: #$hex" }
        val alpha = if (hex.length == 8) hex.substring(6) else "ff"
        return "0x" + (alpha + hex.substring(0, 6)).uppercase()
    }

    private fun terminalColors(name: String, colours: Map<String, String>): String =
        terminalRoles.joinToString(",\n", "internal val $name = intArrayOf(\n", ",\n)\n") { role ->
            "    ${argb(colours.getValue(role))}.toInt()"
        }

    private fun camel(role: String): String =
        role.split('_').mapIndexed { at, part -> if (at == 0) part else part.replaceFirstChar(Char::uppercase) }.joinToString("")

    private fun palette(name: String, colours: Map<String, String>): String =
        roles.joinToString(",\n", "internal val $name = Palette(\n", ",\n)\n") { role ->
            "    ${camel(role)} = Color(${argb(colours.getValue(role))})"
        }

    @TaskAction
    fun generate() {
        val dark = read(darkTheme.get().asFile)
        val light = read(lightTheme.get().asFile)
        val kotlin = kotlinDir.get().asFile.resolve("dev/pjimenez/microide/ui/theme").apply { deleteRecursively(); mkdirs() }
        kotlin.resolve("ThemePalettes.kt").writeText(
            "package dev.pjimenez.microide.ui.theme\n\nimport androidx.compose.ui.graphics.Color\n\n" +
                palette("darkPalette", dark) + "\n" + palette("lightPalette", light) + "\n" +
                terminalColors("darkTerminalColors", dark) + "\n" + terminalColors("lightTerminalColors", light),
        )
        val res = resDir.get().asFile.apply { deleteRecursively() }
        for ((folder, colours) in listOf("values" to light, "values-night" to dark)) {
            res.resolve(folder).apply { mkdirs() }.resolve("palette.xml").writeText(
                "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<resources>\n" +
                    "    <color name=\"window_background\">#${colours.getValue("window_background").take(6)}</color>\n" +
                    "</resources>\n",
            )
        }
    }
}

val sshJobs = providers.gradleProperty("microide.sshJobs").orElse(Runtime.getRuntime().availableProcessors().toString())

val desktopVersion = providers.fileContents(rootProject.layout.projectDirectory.file("../CMakeLists.txt")).asText.map { text ->
    val parts = Regex("""project\(microide VERSION (\d+)\.(\d+)\.(\d+)""").find(text)?.destructured?.toList()?.map(String::toInt)
    checkNotNull(parts) { "CMakeLists.txt names no microide version" }
    check(parts[1] < 100 && parts[2] < 100) { "the version code has two digits for the minor and the patch" }
    parts
}

android {
    namespace = "dev.pjimenez.microide"
    compileSdk {
        version = release(37) {
            minorApiLevel = 2
        }
    }
    ndkVersion = "29.0.14206865"

    defaultConfig {
        applicationId = "dev.pjimenez.microide"
        minSdk = 33
        targetSdk = 37
        val (major, minor, patch) = desktopVersion.get()
        versionCode = major * 10_000 + minor * 100 + patch
        versionName = "$major.$minor.$patch"
        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
        testInstrumentationRunnerArguments["timeout_msec"] = "120000"
        testInstrumentationRunnerArguments["listener"] = "dev.pjimenez.microide.MainThreadOnFailure"
        ndk {
            abiFilters += listOf("arm64-v8a", "x86_64")
        }
        externalNativeBuild {
            cmake {
                targets += "microide_mobile"
                arguments += listOf("-DMICROIDE_MOBILE_SSH_JOBS=${sshJobs.get()}")
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = file("../../CMakeLists.txt")
            version = "4.4.5"
            buildStagingDirectory = file("../../build/android-cxx")
        }
    }

    buildFeatures {
        buildConfig = true
        compose = true
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

androidComponents {
    onVariants { variant ->
        val palette = tasks.register<GeneratePalette>("generate${variant.name.replaceFirstChar(Char::uppercase)}Palette") {
            darkTheme = rootProject.layout.projectDirectory.file("../assets/themes/dark-soft.theme")
            lightTheme = rootProject.layout.projectDirectory.file("../assets/themes/light.theme")
        }
        variant.sources.kotlin?.addGeneratedSourceDirectory(palette, GeneratePalette::kotlinDir)
        variant.sources.res?.addGeneratedSourceDirectory(palette, GeneratePalette::resDir)
        variant.sources.assets?.addStaticSourceDirectory(rootProject.layout.projectDirectory.dir("../assets/fonts").asFile.path)
    }
}

dependencies {
    implementation(platform(libs.compose.bom))
    implementation(libs.compose.ui)
    implementation(libs.compose.material3)
    implementation(libs.androidx.activity.compose)
    implementation(libs.androidx.biometric)
    implementation(libs.androidx.core.ktx)

    testImplementation(libs.junit)
    debugImplementation(libs.compose.ui.test.manifest)

    androidTestImplementation(project(":probe"))
    androidTestImplementation(libs.junit)
    androidTestImplementation(libs.androidx.test.runner)
    androidTestImplementation(libs.androidx.test.ext.junit)
    androidTestImplementation(platform(libs.compose.bom))
    androidTestImplementation(libs.compose.ui.test.junit4)
}
