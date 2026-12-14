import {
  createInstanceIdFactory,
  createEngineLifecycle,
} from '../engine/engineLifecycle';
import { SpeakerEmbeddingErrorCode } from './customConfig';
import SherpaOnnx from '../NativeSherpaOnnx';
import type { SpeakerEmbeddingManager } from './types';
import { sdkError } from '../sdkError';

const nextSpeakerEmbeddingManagerId = createInstanceIdFactory(
  'speakerEmbeddingManager'
);

function flattenEmbeddings(embeddings: Float32Array[], dim: number): number[] {
  const flat: number[] = [];
  for (const emb of embeddings) {
    if (emb.length !== dim) {
      throw sdkError(
        SpeakerEmbeddingErrorCode.INVALID_ARGUMENT,
        `Speaker embedding length ${emb.length} does not match manager dim ${dim}`
      );
    }
    for (let i = 0; i < emb.length; i++) {
      flat.push(emb[i]!);
    }
  }
  return flat;
}

function embeddingToNumberArray(embedding: Float32Array): number[] {
  const out: number[] = new Array(embedding.length);
  for (let i = 0; i < embedding.length; i++) {
    out[i] = embedding[i]!;
  }
  return out;
}

/**
 * Create a native named-speaker manager (enrollment / search / verify).
 * Not used for diarization cluster indices.
 * @throws {Error} Native manager create failed (`Speaker embedding manager creation failed` / `SPEAKER_EMBEDDING_MANAGER_FAILED`).
 */
export async function createSpeakerEmbeddingManager(
  dim: number
): Promise<SpeakerEmbeddingManager> {
  if (!(dim > 0)) {
    throw sdkError(
      SpeakerEmbeddingErrorCode.INVALID_ARGUMENT,
      'Speaker embedding manager requires dim > 0'
    );
  }
  const managerId = nextSpeakerEmbeddingManagerId();
  const init = await SherpaOnnx.createSpeakerEmbeddingManager(managerId, dim);
  if (!init.success) {
    const nativeError = typeof init.error === 'string' ? init.error.trim() : '';
    throw sdkError(
      SpeakerEmbeddingErrorCode.MANAGER_FAILED,
      nativeError.length > 0
        ? `Speaker embedding manager creation failed: ${nativeError}`
        : `Speaker embedding manager creation failed for ${managerId}`
    );
  }

  const lifecycle = createEngineLifecycle({
    destroyedCode: SpeakerEmbeddingErrorCode.DESTROYED,
    instanceId: managerId,
    label: 'Speaker embedding manager',
  });
  const guard = lifecycle.guard;

  return {
    get managerId() {
      return managerId;
    },
    get dim() {
      return dim;
    },
    async add(name: string, embeddings: Float32Array[]): Promise<boolean> {
      guard();
      if (embeddings.length === 0) {
        throw sdkError(
          SpeakerEmbeddingErrorCode.INVALID_ARGUMENT,
          'add() requires at least one embedding'
        );
      }
      const flat = flattenEmbeddings(embeddings, dim);
      const result = await SherpaOnnx.speakerEmbeddingManagerAdd(
        managerId,
        name,
        flat,
        embeddings.length
      );
      return result.ok === true;
    },
    async remove(name: string): Promise<boolean> {
      guard();
      const result = await SherpaOnnx.speakerEmbeddingManagerRemove(
        managerId,
        name
      );
      return result.ok === true;
    },
    async search(embedding: Float32Array, threshold: number): Promise<string> {
      guard();
      const result = await SherpaOnnx.speakerEmbeddingManagerSearch(
        managerId,
        embeddingToNumberArray(embedding),
        threshold
      );
      return typeof result.name === 'string' ? result.name : '';
    },
    async verify(
      name: string,
      embedding: Float32Array,
      threshold: number
    ): Promise<boolean> {
      guard();
      const result = await SherpaOnnx.speakerEmbeddingManagerVerify(
        managerId,
        name,
        embeddingToNumberArray(embedding),
        threshold
      );
      return result.ok === true;
    },
    async contains(name: string): Promise<boolean> {
      guard();
      const result = await SherpaOnnx.speakerEmbeddingManagerContains(
        managerId,
        name
      );
      return result.ok === true;
    },
    async numSpeakers(): Promise<number> {
      guard();
      return SherpaOnnx.speakerEmbeddingManagerNumSpeakers(managerId);
    },
    async listSpeakers(): Promise<string[]> {
      guard();
      const result = await SherpaOnnx.speakerEmbeddingManagerAllSpeakerNames(
        managerId
      );
      return Array.isArray(result.names) ? result.names : [];
    },
    async getEmbedding(name: string): Promise<Float32Array | null> {
      guard();
      if (name.length === 0) {
        throw sdkError(
          SpeakerEmbeddingErrorCode.MANAGER_FAILED,
          'name is empty'
        );
      }
      const result = await SherpaOnnx.speakerEmbeddingManagerGetEmbedding(
        managerId,
        name
      );
      if (result.embedding == null) {
        return null;
      }
      return new Float32Array(result.embedding);
    },
    destroy(): Promise<void> {
      return lifecycle.destroyOnce(() =>
        SherpaOnnx.destroySpeakerEmbeddingManager(managerId)
      );
    },
  };
}
