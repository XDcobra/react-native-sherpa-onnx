import { sdkError } from '../sdkError';

export function modelDirectionMismatch(
  code: string,
  factory: string,
  expected: 'streaming' | 'offline'
) {
  const detected =
    expected === 'streaming' ? 'incompatible with streaming' : 'streaming-only';
  const article = expected === 'streaming' ? 'a' : 'an';
  return sdkError(
    code,
    `model is ${detected}; ${factory} needs ${article} ${expected} model`
  );
}
