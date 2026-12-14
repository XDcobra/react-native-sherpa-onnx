/**
 * Revision of the catalog field derivation (name-only model detect plus
 * {@link rederiveCatalogFields}). Stored in each catalog cache file next to the
 * models it produced; a file written with the current revision is read as is,
 * any other file is derived again once and written back.
 *
 * Bump this whenever the detect rules or the derivation change what they produce
 * for a model id. `catalogDerivation.test.ts` fails when those sources changed
 * without a matching bump, so a stale revision cannot slip through.
 */
export const CATALOG_DERIVATION_REVISION = 10;
