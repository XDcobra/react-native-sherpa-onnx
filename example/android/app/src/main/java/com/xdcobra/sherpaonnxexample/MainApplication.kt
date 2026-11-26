package com.xdcobra.sherpaonnxexample

import android.app.Application
import com.facebook.react.PackageList
import com.facebook.react.ReactApplication
import com.facebook.react.ReactHost
import com.facebook.react.ReactPackage
import com.facebook.react.ReactNativeApplicationEntryPoint.loadReactNative
import com.facebook.react.defaults.DefaultReactHost.getDefaultReactHost

class MainApplication : Application(), ReactApplication {

  override val reactHost: ReactHost by lazy {
    getDefaultReactHost(
      context = applicationContext,
      packageList =
        PackageList(this).packages.apply {
          // Packages that cannot be autolinked yet can be added manually here, for example:
          // add(MyReactNativePackage())
          add(CpuInfoPackage())
          // The SDK's preview fault injection for the device checks: only in a build
          // with the gradle property sherpaOnnxTestFaults=true (gradle.properties).
          runCatching {
            Class.forName("com.sherpaonnx.testfaults.SherpaOnnxTestFaultsPackage")
              .getDeclaredConstructor()
              .newInstance() as ReactPackage
          }.getOrNull()?.let { add(it) }
        },
    )
  }

  override fun onCreate() {
    super.onCreate()
    loadReactNative(this)
  }
}
