import { useEffect } from 'react';
import {
  NavigationContainer,
  createNavigationContainerRef,
} from '@react-navigation/native';
import { Platform, PermissionsAndroid, StyleSheet, View } from 'react-native';
import { SafeAreaProvider } from 'react-native-safe-area-context';
import RootNavigator from './navigation/RootNavigator';
import { DeviceProvidersProvider } from './providers/DeviceProvidersContext';
import { previewChecksRequested } from './screens/video-preview/previewChecks';
import { releaseChecksRequested, runReleaseChecks } from './releaseChecks';
import type { RootStackParamList } from './types/navigation';

const navigationRef = createNavigationContainerRef<RootStackParamList>();

// A preview checks request in the documents dir opens the Video preview screen.
async function openPreviewChecksIfRequested() {
  if (await previewChecksRequested()) {
    navigationRef.navigate('VideoPreview');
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
  }, []);

  return (
    <SafeAreaProvider>
      <DeviceProvidersProvider>
        <View style={styles.container}>
          <View style={styles.content}>
            <NavigationContainer
              ref={navigationRef}
              onReady={openPreviewChecksIfRequested}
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
