import { useEffect } from 'react';
import {
  NavigationContainer,
  createNavigationContainerRef,
} from '@react-navigation/native';
import { Platform, PermissionsAndroid, StyleSheet, View } from 'react-native';
import { SafeAreaProvider } from 'react-native-safe-area-context';
import RootNavigator from './navigation/RootNavigator';
import { DeviceProvidersProvider } from './providers/DeviceProvidersContext';
import { matrixRequestExists } from './screens/composition/compositionMatrix';
import { syncRequestExists } from './screens/composition/syncBench';
import { benchRequestExists } from './screens/video-preview/previewBench';
import { previewChecksRequested } from './screens/video-preview/previewChecks';
import { timelineRequestExists } from './screens/composition/timelineBench';
import { modelChecksRequestExists, runModelChecks } from './modelChecks';
import { releaseChecksRequested, runReleaseChecks } from './releaseChecks';
import { providerChecksRequested, runProviderChecks } from './providerChecks';
import { providerGateRequested, runProviderGate } from './providerGate';
import type { RootStackParamList } from './types/navigation';

const navigationRef = createNavigationContainerRef<RootStackParamList>();

// An export matrix request in the documents dir opens the Composition screen,
// as does a sync run request (`p5-sync`); a preview bench or a preview checks
// request opens the Video preview screen; a model checks request
// (`model-checks`) runs one init and one call per engine family on the
// bundled models.
async function openMatrixIfRequested() {
  if (await matrixRequestExists()) {
    navigationRef.navigate('Composition', { autoMatrix: true });
  } else if (await syncRequestExists()) {
    navigationRef.navigate('Composition', { autoSync: true });
  } else if (await benchRequestExists()) {
    navigationRef.navigate('VideoPreview', { autoBench: true });
  } else if (await previewChecksRequested()) {
    navigationRef.navigate('VideoPreview');
  } else if (await timelineRequestExists()) {
    navigationRef.navigate('Composition', { autoTimeline: true });
  } else if (await modelChecksRequestExists()) {
    await runModelChecks();
  }
}

async function requestAndroidPermissions() {
  if (Platform.OS !== 'android') return;
  try {
    const grants = await PermissionsAndroid.requestMultiple([
      PermissionsAndroid.PERMISSIONS.RECORD_AUDIO,
    ]);

    if (
      grants['android.permission.RECORD_AUDIO'] ===
      PermissionsAndroid.RESULTS.GRANTED
    ) {
      console.log('All permissions granted');
    } else {
      console.log('All required permissions not granted');
    }
  } catch (err) {
    console.warn(err);
  }
}

export default function App() {
  useEffect(() => {
    requestAndroidPermissions();
    // A release checks request in the documents dir runs them in the background.
    releaseChecksRequested()
      .then((requested) => (requested ? runReleaseChecks() : undefined))
      .catch(() => undefined);
    // A provider checks request runs every provider-taking feature per provider.
    providerChecksRequested()
      .then((requested) => (requested ? runProviderChecks() : undefined))
      .catch(() => undefined);
    // A provider gate request runs single device-gate steps (placement, probes, reports).
    providerGateRequested()
      .then((requested) => (requested ? runProviderGate() : undefined))
      .catch(() => undefined);
  }, []);

  return (
    <SafeAreaProvider>
      <DeviceProvidersProvider>
        <View style={styles.container}>
          <View style={styles.content}>
            <NavigationContainer
              ref={navigationRef}
              onReady={openMatrixIfRequested}
            >
              <RootNavigator />
            </NavigationContainer>
          </View>
        </View>
      </DeviceProvidersProvider>
    </SafeAreaProvider>
  );
}

const styles = StyleSheet.create({
  container: {
    flex: 1,
  },
  content: {
    flex: 1,
  },
});
