import com.android.build.api.dsl.LibraryExtension
import com.android.build.api.variant.LibraryAndroidComponentsExtension
import groovy.json.JsonSlurper
import java.io.File
import java.util.concurrent.Callable
import javax.inject.Inject
import org.gradle.process.ExecOperations
import org.jetbrains.kotlin.gradle.dsl.KotlinAndroidProjectExtension

plugins {
    alias(libs.plugins.android.library) apply false
    alias(libs.plugins.kotlin.android) apply false
}

val compileSdkVer = libs.versions.compileSdk.get()
val minSdkVer = libs.versions.minSdk.get()
val javaVer = libs.versions.javaVersion.get()
val xposedApiDep = libs.xposed.api.get().toString()
val androidLibraryPluginId = libs.plugins.android.library.get().pluginId

interface ExecOpsProvider {
    @get:Inject val execOps: ExecOperations
}

val rootExecOps = objects.newInstance(ExecOpsProvider::class.java).execOps

tasks.register<Delete>("clean") {
    group = "build"
    description = "Deletes the root build directory."
    delete(layout.buildDirectory)
}

val cleanTasks = Callable { rootProject.allprojects.mapNotNull { it.tasks.findByName("clean") } }

@Suppress("UNCHECKED_CAST")
fun parseJson(file: File) = JsonSlurper().parse(file) as Map<String, Any?>

@Suppress("UNCHECKED_CAST")
fun Map<String, Any?>.obj(key: String) = this[key] as? Map<String, Any?>

fun Map<String, Any?>.str(key: String) = this[key] as? String

data class PluginDef(
    val dir: File,
    val id: String,
    val version: String,
    val jarName: String?,
    val scriptName: String?,
)

val pluginRoots = listOf("plugins")

val pluginDefs = pluginRoots.flatMap { file(it).listFiles().orEmpty().sortedBy(File::getName) }
    .filter(File::isDirectory)
    .mapNotNull { dir ->
        val manifest = File(dir, "manifest.json").takeIf(File::isFile)?.let(::parseJson)
            ?: return@mapNotNull null
        val id = manifest.str("id") ?: return@mapNotNull null
        val version = manifest.str("version") ?: return@mapNotNull null
        val dist = manifest.obj("dist").orEmpty()
        PluginDef(dir, id, version, dist.obj("android")?.str("path"), dist.str("script"))
    }

configure(subprojects.filter { project -> pluginRoots.any { project.path.startsWith(":$it:") } }) {
    pluginManager.apply(androidLibraryPluginId)

    extensions.configure<LibraryExtension> {
        namespace = "valenced.plugin." + name.replace(Regex("[^A-Za-z0-9]"), "_")
        compileSdk = compileSdkVer.toInt()
        defaultConfig { minSdk = minSdkVer.toInt() }
        compileOptions {
            sourceCompatibility = JavaVersion.toVersion(javaVer)
            targetCompatibility = JavaVersion.toVersion(javaVer)
        }
        sourceSets {
            named("main") { kotlin.directories += "src/main/kotlin" }
        }
    }

    extensions.configure<KotlinAndroidProjectExtension> {
        jvmToolchain(javaVer.toInt())
    }

    tasks.configureEach {
        if (name.contains("Lint") || name.startsWith("lint")) enabled = false
    }

    dependencies {
        // Provided at runtime by the host, so never bundled.
        add("compileOnly", xposedApiDep)
    }

    val androidExt = extensions.getByType<LibraryExtension>()
    val sdkDirProvider = extensions.getByType<LibraryAndroidComponentsExtension>().sdkComponents.sdkDirectory
    val execOps = objects.newInstance(ExecOpsProvider::class.java).execOps

    tasks.register("dexJar") {
        group = "valenced"
        description = "Compiles this plugin into a DEX-containing JAR loadable by DexClassLoader."
        dependsOn("compileReleaseKotlin", "compileReleaseJavaWithJavac")
        mustRunAfter(cleanTasks)

        val classDirs = files(
            layout.buildDirectory.dir("intermediates/built_in_kotlinc/release/compileReleaseKotlin/classes"),
            layout.buildDirectory.dir("tmp/kotlin-classes/release"),
            layout.buildDirectory.dir("intermediates/javac/release/classes"),
        )
        inputs.files(classDirs).withPropertyName("classDirs").optional()

        val resources = fileTree("src/main/resources")
        inputs.files(resources).withPropertyName("resources").optional()

        val outJar = layout.buildDirectory.file("outputs/plugin/plugin.jar")
        outputs.file(outJar).withPropertyName("dexJar")

        val buildToolsVersion = androidExt.buildToolsVersion

        doLast {
            val classFiles = classDirs.asFileTree.matching { include("**/*.class") }.files
            if (classFiles.isEmpty()) error("No compiled classes found to dex in $path.")

            val sdkDir = sdkDirProvider.get().asFile
            val d8 = File(sdkDir, "build-tools").listFiles()
                ?.sortedByDescending(File::getName)
                ?.map { File(it, "d8") }
                ?.firstOrNull(File::isFile)
                ?: file("$sdkDir/build-tools/$buildToolsVersion/d8")
            val androidJar = file("$sdkDir/platforms/android-$compileSdkVer/android.jar")
            require(d8.exists()) { "d8 not found at $d8" }
            require(androidJar.exists()) { "android.jar not found at $androidJar" }

            val out = outJar.get().asFile
            out.parentFile.mkdirs()
            execOps.exec {
                commandLine(
                    d8.absolutePath,
                    "--min-api", minSdkVer,
                    "--lib", androidJar.absolutePath,
                    "--output", out.absolutePath,
                    *classFiles.map { it.absolutePath }.toTypedArray(),
                )
            }

            if (!resources.isEmpty) {
                java.nio.file.FileSystems.newFileSystem(out.toPath()).use { jar ->
                    resources.visit {
                        val target = jar.getPath(relativePath.pathString)
                        if (isDirectory) java.nio.file.Files.createDirectories(target)
                        else java.nio.file.Files.copy(file.toPath(), target)
                    }
                }
            }

            logger.lifecycle("Dexed $path -> ${out.relativeTo(rootProject.projectDir)}")
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Native libraries (NDK) — built before the JS/package steps.
// ---------------------------------------------------------------------------------------------

val buildNativeLibs = tasks.register("buildNativeLibs") {
    group = "valenced"
    description = "Compiles every plugin's native/*.c into assets/lib/<abi>/*.so with the NDK."

    val ndk = System.getenv("ANDROID_NDK_LATEST_HOME") ?: System.getenv("ANDROID_NDK_HOME") ?: System.getenv("ANDROID_NDK") ?: ""
    val bin = File(ndk, "toolchains/llvm/prebuilt/linux-x86_64/bin")
    pluginDefs.forEach { def ->
        val nativeDir = File(def.dir, "native")
        if (!nativeDir.isDirectory) return@forEach
        val name = def.dir.name.replace("-", "")
        val outDir = File(def.dir, "assets/lib")
        inputs.dir(nativeDir).withPropertyName("native_${def.dir.name}")
        outputs.dir(outDir).withPropertyName("libs_${def.dir.name}")

        doLast {
            if (!bin.isDirectory) error("Android NDK not found (looked in $bin). Set ANDROID_NDK_HOME.")
            val aar = File(outDir, "arm64-v8a").apply { mkdirs() }
            val ar32 = File(outDir, "armeabi-v7a").apply { mkdirs() }
            val sources = nativeDir.listFiles { f -> f.isFile && (f.name.endsWith(".c") || f.name.endsWith(".h")) }!!
            rootExecOps.exec {
                workingDir = nativeDir
                commandLine(
                    File(bin, "aarch64-linux-android24-clang").absolutePath,
                    "-shared", "-fPIC", "-O2", "-Wall", "-Wno-unused-parameter",
                    *sources.filter { it.name.endsWith(".c") }.map { it.absolutePath }.toTypedArray(),
                    "-lOpenSLES", "-llog", "-lm",
                    "-o", File(aar, "lib$name.so").absolutePath,
                )
            }
            rootExecOps.exec {
                workingDir = nativeDir
                commandLine(
                    File(bin, "armv7a-linux-androideabi24-clang").absolutePath,
                    "-shared", "-fPIC", "-O2", "-Wall", "-Wno-unused-parameter",
                    *sources.filter { it.name.endsWith(".c") }.map { it.absolutePath }.toTypedArray(),
                    "-lOpenSLES", "-llog", "-lm",
                    "-o", File(ar32, "lib$name.so").absolutePath,
                )
            }
            logger.lifecycle("Built native libraries for ${def.id}")
        }
    }
}

// ---------------------------------------------------------------------------------------------
// JS bundles (one task per plugin) and per-plugin packaging into build/dist/<id>@<version>.zip
// ---------------------------------------------------------------------------------------------

val jsConfigFiles = files("package.json", "tsconfig.base.json", "package-lock.json")

val installJs = tasks.register("installJs") {
    group = "valenced"
    description = "Installs the JS dependencies needed to build plugin bundles."
    mustRunAfter(cleanTasks)
    inputs.files(jsConfigFiles).withPropertyName("config")
    val stamp = layout.buildDirectory.file("tmp/installJs.stamp")
    outputs.file(stamp).withPropertyName("stamp")
    outputs.upToDateWhen { File(rootDir, "node_modules").isDirectory }

    doLast {
        rootExecOps.exec {
            workingDir = rootDir
            commandLine("bun", "install")
        }
        stamp.get().asFile.apply { parentFile.mkdirs() }.writeText("bun")
    }
}

val buildJs = tasks.register("buildJs") {
    group = "valenced"
    description = "Builds every plugin's JS bundle via the valenced-plugin CLI."
}

val jsDev = providers.gradleProperty("dev").map { it != "false" }.orElse(false)

fun taskSuffix(dirName: String): String =
    dirName.split(Regex("[^A-Za-z0-9]")).filter(String::isNotEmpty)
        .joinToString("") { it.replaceFirstChar(Char::uppercase) }

val buildJsTasks = pluginDefs.filter { it.scriptName != null }.associate { def ->
    val name = def.dir.name
    val task = tasks.register("buildJs${taskSuffix(name)}") {
        group = "valenced"
        description = "Builds the JS bundle of '${def.id}' via the valenced-plugin CLI."
        dependsOn(installJs)
        mustRunAfter(cleanTasks)

        inputs.files(jsConfigFiles).withPropertyName("config")
        inputs.property("dev", jsDev)
        inputs.files(fileTree(def.dir) { exclude("build/**", "src/**", "assets/**") }).withPropertyName("sources")
        outputs.dir(File(def.dir, "build/js")).withPropertyName("bundle")

        doLast {
            val dev = jsDev.get()
            rootExecOps.exec {
                workingDir = rootDir
                val args = listOf("--plugins-dir", def.dir.parentFile.name, name)
                commandLine(listOf("bun", "--bun", "run", "build") + args + listOfNotNull("--dev".takeIf { dev }))
            }
        }
    }
    buildJs.configure { dependsOn(task) }
    def.dir to task
}

val cleanDist = tasks.register<Delete>("cleanDist") {
    group = "valenced"
    description = "Deletes packaged plugin archives so their digests are regenerated."
    delete(layout.buildDirectory.dir("dist"))
    outputs.upToDateWhen { false }
}

val packageAllPlugins = tasks.register("packageAllPlugins") {
    group = "valenced"
    description = "Builds and packages every plugin into build/dist/<id>@<version>.zip."
}

pluginDefs.forEach { def ->
    val (dir, id, version, jarName, scriptName) = def
    val pkg = tasks.register<Zip>("package${taskSuffix(dir.name)}") {
        group = "valenced"
        description = "Packages '$id' into a distributable ZIP."
        dependsOn(cleanDist)
        buildJsTasks[dir]?.let { dependsOn(it) }
        if (File(dir, "native").isDirectory) dependsOn(buildNativeLibs)
        mustRunAfter(cleanTasks)

        from(File(dir, "manifest.json"))

        if (jarName != null && File(dir, "src/main").isDirectory) {
            val nativePath = ":${dir.parentFile.name}:${dir.name}"
            dependsOn("$nativePath:dexJar")
            from(provider { project(nativePath).tasks.named("dexJar").get().outputs.files.singleFile }) {
                rename { jarName }
            }
        }

        if (scriptName != null) {
            from(File(dir, "build/js")) {
                include("index.js")
                rename { scriptName }
            }
        }

        // `assets/` is filled by buildNativeLibs at execution time, so wire the whole
        // directory lazily instead of checking at configuration time.
        if (File(dir, "native").isDirectory) {
            val assets = File(dir, "assets")
            from(assets) { into("assets") }
        }

        archiveFileName.set("$id@$version.zip")
        destinationDirectory.set(layout.buildDirectory.dir("dist"))
        doLast { logger.lifecycle("Packaged $id -> ${archiveFile.get().asFile.relativeTo(rootDir)}") }
    }

    packageAllPlugins.configure { dependsOn(pkg) }
}
