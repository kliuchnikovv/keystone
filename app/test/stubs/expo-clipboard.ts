// expo-clipboard is a native module; under vitest there is no system clipboard,
// so the stub just resolves. Tests that need to check what was copied can spy
// on `setStringAsync` directly.
export async function setStringAsync(_text: string): Promise<boolean> {
  return true;
}

export async function getStringAsync(): Promise<string> {
  return '';
}
