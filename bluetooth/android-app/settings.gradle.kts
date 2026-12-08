// Some networks block repo.maven.apache.org (HTTP 403), so Google's official Maven
// Central mirror is used instead and listed before the plugin portal (the portal
// redirects some artifacts to repo.maven.apache.org).
val mavenCentralMirror = "https://maven-central.storage-download.googleapis.com/maven2/"

pluginManagement {
    repositories {
        google()
        maven("https://maven-central.storage-download.googleapis.com/maven2/")
        gradlePluginPortal()
    }
}
dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        maven(mavenCentralMirror)
    }
}
rootProject.name = "PocketGrokBle"
include(":app")
