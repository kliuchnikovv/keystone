import { fileURLToPath } from 'node:url';
import { defineConfig } from 'vitest/config';

// UI tests render the real components with react-native-web in jsdom (a file opts in
// with `// @vitest-environment jsdom`); everything else runs in plain Node. expo-modules-core
// needs a native runtime, so tests get a stub that reports "no native modules".
export default defineConfig({
  esbuild: { jsx: 'automatic' },
  resolve: {
    alias: {
      'react-native': 'react-native-web',
      // Flow-typed sources; the UI tests only need something that occupies the icon's box.
      'react-native-svg': fileURLToPath(new URL('./test/stubs/react-native-svg.tsx', import.meta.url)),
      'expo-modules-core': fileURLToPath(new URL('./test/stubs/expo-modules-core.ts', import.meta.url)),
      // The keychain needs a device; the stub keeps the key in memory, so the
      // tests exercise the real device-key path rather than a parallel one.
      'expo-secure-store': fileURLToPath(new URL('./test/stubs/expo-secure-store.ts', import.meta.url)),
      'expo-file-system': fileURLToPath(new URL('./test/stubs/expo-file-system.ts', import.meta.url)),
      // The camera needs a real device; the stub reads the code the test queued.
      'expo-camera': fileURLToPath(new URL('./test/stubs/expo-camera.tsx', import.meta.url)),
      'expo-clipboard': fileURLToPath(new URL('./test/stubs/expo-clipboard.ts', import.meta.url)),
      // The Geist packages require their .ttf files, which Node cannot parse.
      '@expo-google-fonts/geist-mono/500Medium': fileURLToPath(new URL('./test/stubs/geist-mono.ts', import.meta.url)),
      '@expo-google-fonts/geist/700Bold': fileURLToPath(new URL('./test/stubs/geist.ts', import.meta.url)),
      '@expo-google-fonts/geist/600SemiBold': fileURLToPath(new URL('./test/stubs/geist.ts', import.meta.url)),
      '@expo-google-fonts/geist/500Medium': fileURLToPath(new URL('./test/stubs/geist.ts', import.meta.url)),
      '@expo-google-fonts/geist/400Regular': fileURLToPath(new URL('./test/stubs/geist.ts', import.meta.url)),
      '@expo-google-fonts/geist-mono': fileURLToPath(new URL('./test/stubs/geist-mono.ts', import.meta.url)),
      '@expo-google-fonts/geist': fileURLToPath(new URL('./test/stubs/geist.ts', import.meta.url)),
    },
  },
  test: { include: ['test/**/*.test.{ts,tsx}'], environment: 'node' },
});
