/** @file AsyncHttpsStaticFile.h
 * @brief Public MIME resolution, URL mapping, and bounded static-file API.
 */
#pragma once

#include "AsyncHttpsServer.h"
#include <FS.h>

namespace async_https {

/** @brief Select the validator strategy for static-file responses. */
enum class StaticFileValidator : uint8_t {
    Disabled = 0,  /**< Disable ETag, Last-Modified, and conditional 304 evaluation. */
    FileMetadata,   /**< Derive validators from filesystem metadata. */
    ContentHash,    /**< Derive validators from file contents. */
};

/** @brief Resolves a logical URL path to a MIME type.
 * @param logicalUrlPath Normalized path relative to the configured filesystem root.
 * @param userContext Borrowed context from `StaticFileOptions::contentTypeContext`.
 * @return NUL-terminated MIME type, or null to use the built-in extension map.
 */
using StaticContentTypeResolver = const char* (*)(const char* logicalUrlPath,
                                                   void* userContext);

/** @brief URL mapping, cache, compression, validation, and streaming policy for static files. */
struct StaticFileOptions {
    // URL prefix is matched on path-component boundaries. filesystemRoot is
    // prepended after the prefix is removed; neither value may contain '..'.
    const char* urlPrefix = "/";             /**< URL path prefix matched on component boundaries. */
    const char* filesystemRoot = "/";        /**< Root prepended after removing `urlPrefix`; traversal is rejected. */
    const char* defaultDocument = "index.html";/**< File served for a directory URL. */
    const char* cacheControl = "no-cache";    /**< Cache-Control value for successful file responses. */
    const char* contentTypeOverride = nullptr; /**< Optional MIME type override for all served files. */
    const char* contentDisposition = nullptr;  /**< Optional Content-Disposition response value. */
    size_t chunkBytes = 2048;                  /**< Bounded file-read and response-send chunk size. */
    bool servePrecompressedGzip = true;         /**< Serve a sibling `.gz` file when accepted by the request. */
    bool spaFallback = false;                   /**< Serve the default document for unknown extensionless paths. */
    bool addSecurityHeaders = true;             /**< Add the library's static-response security headers. */
    StaticFileValidator validator = StaticFileValidator::FileMetadata; /**< Conditional-request validator policy. */
    StaticContentTypeResolver contentTypeResolver = nullptr; /**< Optional application MIME resolver. */
    void* contentTypeContext = nullptr;          /**< Borrowed context passed to `contentTypeResolver`. */
};

/** @brief Map one browser-facing URL and stream its filesystem object in bounded chunks.
 *
 * File reads and response sends execute synchronously on the route worker.
 * Keep the filesystem, options strings, resolver, and resolver context alive
 * through the call. `GET` and `HEAD` are supported.
 * @param request Callback-scoped request view.
 * @param response Callback-scoped response writer.
 * @param filesystem Mounted filesystem used for reads.
 * @param options URL mapping and response options.
 * @return Core status for a completed response or a transport/response failure.
 */
Status serveStaticFile(const RequestView& request,
                       ResponseWriter& response,
                       fs::FS& filesystem,
                       const StaticFileOptions& options);

/** @brief Stream an exact filesystem path without URL mapping or MIME detection.
 * @param response Callback-scoped response writer.
 * @param filesystem Mounted filesystem used for reads.
 * @param path Exact filesystem path, including its leading slash.
 * @param contentType NUL-terminated response MIME type.
 * @param chunkBytes Bounded read/send buffer size.
 * @return Core status; file errors are reported before response finalization where possible.
 */
Status streamFile(ResponseWriter& response,
                      fs::FS& filesystem,
                      const char* path,
                      const char* contentType,
                      size_t chunkBytes);

}  // namespace async_https

