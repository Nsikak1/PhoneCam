# Fix Android 5 (API 21) Compatibility and Build Errors

The project currently fails to build because it uses Jetpack Compose version 1.10.0 (via Compose BOM 2025.12.00), which has bumped the minimum supported SDK version to API level 23. The user wants the project to be compatible with Android 5 (API level 21).

## User Review Required

> [!IMPORTANT]
> To support Android 5 (API 21), we must downgrade the Jetpack Compose libraries to a version that still supports this API level. I propose downgrading to the **Compose BOM 2024.12.01** series, which was the last major cycle supporting API 21.

> [!NOTE]
> Downgrading the Compose version might affect the availability of some very new features, but for the current `MainActivity.kt` implementation (which uses `NavigationSuiteScaffold` and basic Compose components), the 2024.12.01 version should be fully compatible.

## Proposed Changes

### Build Configuration

#### [MODIFY] [libs.versions.toml](file:///home/pen/AndroidStudioProjects/Version5/gradle/libs.versions.toml)
- Downgrade `composeBom` to `2024.12.01`.
- Ensure other library versions (like `activityCompose`, `lifecycleRuntimeKtx`) are compatible with the downgraded BOM.
- Adjust `agp` and `kotlin` to versions that were stable during the 2024.12.01 cycle if needed (e.g., AGP 8.7.x and Kotlin 2.1.0).

#### [MODIFY] [build.gradle.kts](file:///home/pen/AndroidStudioProjects/Version5/app/build.gradle.kts)
- Verify `minSdk` is 21 (already is, but double-check).
- Consider lowering `compileSdk` and `targetSdk` to 35 (Android 15) to use stable SDKs, unless API 36 is specifically required. Given the context of "compatible with Android 5", using stable modern SDKs is usually better than preview ones.

## Verification Plan

### Automated Tests
- Run `./gradlew app:assembleDebug` to verify the build succeeds without manifest merger errors.
- Run unit tests if any exist.

### Manual Verification
- Deploy to an Android 5.0 (API 21) emulator or device to ensure it runs without crashes.
- Verify that `NavigationSuiteScaffold` behaves correctly on the older version.
