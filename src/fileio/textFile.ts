import SherpaOnnx from '../NativeSherpaOnnx';
import { saveText } from './index';
import { FileIOErrorCode } from './types';
import { nativeErrorCode } from '../nativeBridge/nativeErrors';

/**
 * Internal helpers for large app-owned UTF-8 text files (catalog caches).
 *
 * Reading and writing happen natively, so the text crosses the bridge as one
 * string. The `readFile` / `writeFile` pair of `@dr.pogodin/react-native-fs`
 * moves the bytes as base64 and decodes them with the JS `Buffer` polyfill, which
 * costs seconds on the Hermes JS thread for multi-megabyte JSON.
 */

/**
 * Read a UTF-8 text file natively. Resolves `null` when the file does not exist.
 * A leading byte order mark is removed. Invalid UTF-8 and other read errors reject
 * with `FILEIO_READ_FAILED`.
 */
export async function readTextFileOrNull(path: string): Promise<string | null> {
  try {
    return await SherpaOnnx.readText({ kind: 'fs', path }, 'utf8');
  } catch (error) {
    if (nativeErrorCode(error) === FileIOErrorCode.NOT_FOUND) {
      return null;
    }
    throw error;
  }
}

/** Write a UTF-8 text file natively, creating parent directories and replacing an existing file. */
export async function writeTextFile(path: string, text: string): Promise<void> {
  await saveText(text, { kind: 'fs', path });
}
