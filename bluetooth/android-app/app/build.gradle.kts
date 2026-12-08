plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

// Real origin: gitignored local.properties WORKER_BASE_URL, or -PWORKER_BASE_URL.
// The committed default is a placeholder, not a live Worker.
val pocketLocalProps = java.util.Properties().apply {
    val f = rootProject.file("local.properties")
    if (f.exists()) f.inputStream().use { load(it) }
}
val pocketWorkerBase = pocketLocalProps.getProperty("WORKER_BASE_URL")
    ?: (findProperty("WORKER_BASE_URL") as String?)
    ?: "https://YOUR_WORKER.example.workers.dev"

android {
    namespace = "dev.pocketgrok.app"
    compileSdk = 35
    buildToolsVersion = "35.0.0"
    defaultConfig {
        applicationId = "dev.pocketgrok.app"
        minSdk = 31
        targetSdk = 35
        versionCode = 1
        versionName = "0.1.0-skeleton"
        // Base URL only. Tokens are enrolled at runtime (QR / #token= fragment) and never built in.
        buildConfigField(
            "String",
            "WORKER_BASE_URL",
            "\"${pocketWorkerBase.replace("\"", "")}\""
        )
    }
    buildFeatures { compose = true; buildConfig = true }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
}

dependencies {
    val composeBom = platform("androidx.compose:compose-bom:2024.12.01")
    implementation(composeBom)
    implementation("androidx.core:core-ktx:1.15.0")
    implementation("androidx.activity:activity-compose:1.9.3")
    implementation("androidx.lifecycle:lifecycle-runtime-ktx:2.8.7")
    implementation("androidx.lifecycle:lifecycle-service:2.8.7")
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.material3:material3")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.9.0")
    testImplementation("junit:junit:4.13.2")
}
