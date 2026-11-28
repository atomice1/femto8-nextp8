/**
 * Copyright (C) 2026 Chris January
 * 
 * BBS cart cache management
 */

#ifndef P8_CACHE_H
#define P8_CACHE_H

#include <stdbool.h>
#include <stddef.h>

/**
 * Download progress callback.
 *
 * Called with the number of bytes received from the network since the
 * previous call: roughly every 2 KB while data arrives, and once more with
 * the remainder when the connection closes.  These are raw transport bytes
 * (including TLS and HTTP overhead), not bytes of the cart file, so keep a
 * running total to show how much has been received.
 *
 * @param bytes     Bytes received since the previous call
 * @param user_data The user_data passed to cache_download(_to_dir)
 */
typedef void (*cache_progress_fn)(size_t bytes, void *user_data);

/**
 * Download a cart from the BBS and cache it.
 *
 * @param cart_id BBS cart ID to download
 * @param filename_out Output buffer for cached filename
 * @param max_filename_length Maximum length of filename buffer
 * @param progress Progress callback (can be NULL)
 * @param user_data User data passed to the progress callback
 * @return 0 on success, -1 on failure (check errno)
 */
int cache_download(const char *cart_id, char *filename_out, unsigned max_filename_length,
                   cache_progress_fn progress, void *user_data);

/**
 * Download a cart from the BBS to a specific directory.
 *
 * @param cart_id BBS cart ID to download
 * @param download_dir Target directory for download
 * @param filename_out Output buffer for cached filename (full path)
 * @param max_filename_length Maximum length of filename buffer
 * @param force_download If true, download the cart even if it is already cached
 * @param progress Progress callback (can be NULL); not called for a cached cart
 * @param user_data User data passed to the progress callback
 * @return 0 on success, -1 on failure (check errno)
 */
int cache_download_to_dir(const char *cart_id, const char *download_dir, char *filename_out, unsigned max_filename_length, bool force_download,
                          cache_progress_fn progress, void *user_data);

#endif /* P8_CACHE_H */
