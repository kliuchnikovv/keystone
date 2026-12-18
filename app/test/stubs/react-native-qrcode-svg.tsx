// This file used to stub `react-native-qrcode-svg`, which the app no longer
// uses: the QR code is drawn module by module out of react-native-svg (which
// is stubbed in `react-native-svg.tsx`) from the matrix that `qrcode-generator`
// computes.  The real package has no dependencies of its own and is CommonJS,
// which vitest and esbuild read without help, so there is nothing to stub.
//
// The file is kept as a marker so the history stays readable; it is not
// referenced by vitest.config.ts.
export {};
