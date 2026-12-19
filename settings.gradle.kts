import java.io.File

pluginManagement {
    repositories {
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositories {
        google()
        mavenCentral()
        maven(url = "https://api.xposed.info/")
    }
}

rootProject.name = "voice-instrument"

val pluginRoots = listOf("plugins")

pluginRoots.forEach { root ->
    file(root).listFiles()
        ?.filter { it.isDirectory && File(it, "src/main").isDirectory }
        ?.sortedBy { it.name }
        ?.forEach { dir -> include(":$root:${dir.name}") }
}
