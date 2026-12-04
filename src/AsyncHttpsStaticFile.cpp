#include "AsyncHttpsStaticFile.h"
#include "AsyncHttpsDiagnostics.h"
#include "AsyncHttpsMemory.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <new>

namespace async_https {
namespace {

constexpr size_t kMaxUrlPathBytes = 192;
constexpr size_t kMaxFilesystemPathBytes = 256;
constexpr size_t kValidatorReadBytes = 256;

int hexValue(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

bool isPathSeparator(char value) {
    return value == '/' || value == '\\';
}

bool hasUnsafeSegment(const char* path) {
    if (path == nullptr) return true;
    const char* segment = path;
    for (const char* cursor = path;; ++cursor) {
        const char value = *cursor;
        if (value == '\0' || isPathSeparator(value)) {
            const size_t bytes = static_cast<size_t>(cursor - segment);
            if ((bytes == 1 && segment[0] == '.') ||
                (bytes == 2 && segment[0] == '.' && segment[1] == '.')) {
                return true;
            }
            if (value == '\0') return false;
            segment = cursor + 1;
        } else if (static_cast<unsigned char>(value) < 0x20 || value == ':') {
            return true;
        }
    }
}

bool decodeUrlPath(const char* uri, char* output, size_t outputBytes) {
    if (uri == nullptr || output == nullptr || outputBytes < 2 || uri[0] != '/') return false;
    size_t written = 0;
    for (size_t read = 0; uri[read] != '\0' && uri[read] != '?' && uri[read] != '#'; ++read) {
        unsigned char value = static_cast<unsigned char>(uri[read]);
        if (value == '%') {
            const int high = hexValue(uri[read + 1]);
            const int low = uri[read + 1] == '\0' ? -1 : hexValue(uri[read + 2]);
            if (high < 0 || low < 0) return false;
            value = static_cast<unsigned char>((high << 4) | low);
            read += 2;
            // Encoded separators and NUL are rejected to avoid a second path
            // normalization pass by the filesystem.
            if (value == 0 || isPathSeparator(static_cast<char>(value))) return false;
        }
        if (value < 0x20 || value == 0x7f || value == '\\') {
            return false;
        }
        if (written + 1 >= outputBytes) return false;
        output[written++] = static_cast<char>(value);
    }
    output[written] = '\0';
    return !hasUnsafeSegment(output);
}

bool validBasePath(const char* path, bool mustBeAbsolute) {
    if (path == nullptr || path[0] == '\0' || (mustBeAbsolute && path[0] != '/') ||
        strchr(path, '?') != nullptr || strchr(path, '#') != nullptr || strchr(path, '%') != nullptr ||
        strchr(path, '\\') != nullptr) {
        return false;
    }
    return !hasUnsafeSegment(path);
}

void trimTrailingSlash(char* path) {
    size_t bytes = strlen(path);
    while (bytes > 1 && path[bytes - 1] == '/') path[--bytes] = '\0';
}

bool startsWith(const char* value, const char* prefix) {
    return strncmp(value, prefix, strlen(prefix)) == 0;
}

bool joinPath(const char* root, const char* relative, char* output, size_t outputBytes) {
    if (!validBasePath(root, true) || relative == nullptr || output == nullptr) return false;
    char normalizedRoot[kMaxFilesystemPathBytes];
    const size_t rootBytes = strlen(root);
    if (rootBytes >= sizeof(normalizedRoot)) return false;
    memcpy(normalizedRoot, root, rootBytes + 1);
    trimTrailingSlash(normalizedRoot);

    while (*relative == '/') ++relative;
    const size_t normalizedRootBytes = strlen(normalizedRoot);
    const size_t relativeBytes = strlen(relative);
    const bool needsSeparator = normalizedRootBytes != 1 || normalizedRoot[0] != '/';
    const size_t total = normalizedRootBytes + (needsSeparator ? 1 : 0) + relativeBytes;
    if (total + 1 > outputBytes) return false;
    memcpy(output, normalizedRoot, normalizedRootBytes);
    size_t offset = normalizedRootBytes;
    if (needsSeparator) output[offset++] = '/';
    memcpy(output + offset, relative, relativeBytes + 1);
    return true;
}

bool appendDefaultDocument(char* relative, size_t relativeBytes, const char* document) {
    if (relative == nullptr || document == nullptr || document[0] == '\0' ||
        !validBasePath(document, false)) {
        return false;
    }
    while (*document == '/') ++document;
    if (*document == '\0') return false;
    const size_t documentBytes = strlen(document);
    const size_t prefixBytes = strlen(relative);
    const bool needsSeparator = prefixBytes != 0 && relative[prefixBytes - 1] != '/';
    const size_t total = prefixBytes + (needsSeparator ? 1 : 0) + documentBytes;
    if (total >= relativeBytes) return false;
    size_t offset = prefixBytes;
    if (needsSeparator) relative[offset++] = '/';
    memcpy(relative + offset, document, documentBytes + 1);
    return true;
}

bool acceptsGzip(const RequestView& request) {
    char header[192] = {};
    if (request.copyHeaderValue("Accept-Encoding", header, sizeof(header)) != Status::Ok) return false;

    bool wildcardAllowed = false;
    const char* token = header;
    while (*token != '\0') {
        while (*token == ' ' || *token == '\t' || *token == ',') ++token;
        const char* tokenEnd = token;
        while (*tokenEnd != '\0' && *tokenEnd != ',' && *tokenEnd != ';') ++tokenEnd;
        const size_t tokenBytes = static_cast<size_t>(tokenEnd - token);
        bool enabled = true;
        const char* parameter = tokenEnd;
        while (*parameter == ' ' || *parameter == '\t') ++parameter;
        if (*parameter == ';') {
            ++parameter;
            while (*parameter == ' ' || *parameter == '\t') ++parameter;
            if (parameter[0] == 'q' && parameter[1] == '=') {
                const char* value = parameter + 2;
                char* end = nullptr;
                const float quality = strtof(value, &end);
                enabled = end != value && quality > 0.0f;
            }
        }
        if (tokenBytes == 4 && strncasecmp(token, "gzip", 4) == 0) return enabled;
        if (tokenBytes == 1 && token[0] == '*') wildcardAllowed = enabled;
        token = tokenEnd;
        while (*token != '\0' && *token != ',') ++token;
        if (*token == ',') ++token;
    }
    return wildcardAllowed;
}

bool hasExtension(const char* path) {
    const char* slash = strrchr(path, '/');
    const char* dot = strrchr(path, '.');
    return dot != nullptr && (slash == nullptr || dot > slash) && dot[1] != '\0';
}

bool hasGzipSuffix(const char* path) {
    const size_t bytes = strlen(path);
    return bytes >= 3 && strcasecmp(path + bytes - 3, ".gz") == 0;
}

bool hasGzipSibling(fs::FS& filesystem, const char* path) {
    char gzipPath[kMaxFilesystemPathBytes];
    const size_t pathBytes = strlen(path);
    if (pathBytes + 4 > sizeof(gzipPath)) return false;
    memcpy(gzipPath, path, pathBytes);
    memcpy(gzipPath + pathBytes, ".gz", 4);
    File candidate = filesystem.open(gzipPath, "r");
    const bool found = static_cast<bool>(candidate) && !candidate.isDirectory();
    if (candidate) candidate.close();
    return found;
}

const char* defaultContentType(const char* path) {
    const char* slash = strrchr(path, '/');
    const char* extension = strrchr(path, '.');
    if (extension == nullptr || (slash != nullptr && extension < slash)) return "application/octet-stream";
    ++extension;

    struct MimeEntry { const char* extension; const char* type; };
    static const MimeEntry entries[] = {
        {"html", "text/html; charset=utf-8"}, {"htm", "text/html; charset=utf-8"},
        {"css", "text/css; charset=utf-8"}, {"js", "application/javascript; charset=utf-8"},
        {"mjs", "application/javascript; charset=utf-8"}, {"json", "application/json; charset=utf-8"},
        {"map", "application/json; charset=utf-8"}, {"webmanifest", "application/manifest+json; charset=utf-8"},
        {"xml", "application/xml; charset=utf-8"}, {"txt", "text/plain; charset=utf-8"},
        {"csv", "text/csv; charset=utf-8"}, {"svg", "image/svg+xml"}, {"png", "image/png"},
        {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"gif", "image/gif"},
        {"webp", "image/webp"}, {"avif", "image/avif"}, {"ico", "image/x-icon"},
        {"woff", "font/woff"}, {"woff2", "font/woff2"}, {"ttf", "font/ttf"},
        {"otf", "font/otf"}, {"eot", "application/vnd.ms-fontobject"}, {"wasm", "application/wasm"},
        {"pdf", "application/pdf"}, {"zip", "application/zip"}, {"gz", "application/gzip"},
        {"bin", "application/octet-stream"}, {"cbor", "application/cbor"}, {"mp3", "audio/mpeg"},
        {"mp4", "video/mp4"}, {"webm", "video/webm"}, {"wav", "audio/wav"},
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
        if (strcasecmp(extension, entries[i].extension) == 0) return entries[i].type;
    }
    return "application/octet-stream";
}

bool calculateContentTag(File& file, size_t fileBytes, char* output, size_t outputBytes) {
    if (!file.seek(0)) return false;
    uint64_t hash = UINT64_C(14695981039346656037);
    uint8_t buffer[kValidatorReadBytes];
    size_t processed = 0;
    while (processed < fileBytes) {
        const size_t wanted = (fileBytes - processed < sizeof(buffer))
                                  ? fileBytes - processed : sizeof(buffer);
        const size_t count = file.read(buffer, wanted);
        if (count == 0) return false;
        for (size_t i = 0; i < count; ++i) {
            hash ^= buffer[i];
            hash *= UINT64_C(1099511628211);
        }
        processed += count;
    }
    if (!file.seek(0)) return false;
    const int written = snprintf(output, outputBytes, "W/\"%08lx-%016llx\"",
                                 static_cast<unsigned long>(fileBytes),
                                 static_cast<unsigned long long>(hash));
    return written > 0 && static_cast<size_t>(written) < outputBytes;
}

bool makeMetadataTag(File& file, size_t fileBytes, char* output, size_t outputBytes,
                     time_t* lastWrite) {
    *lastWrite = file.getLastWrite();
    if (*lastWrite <= 0) return false;
    const int written = snprintf(output, outputBytes, "W/\"%08lx-%08lx\"",
                                 static_cast<unsigned long>(fileBytes),
                                 static_cast<unsigned long>(*lastWrite));
    return written > 0 && static_cast<size_t>(written) < outputBytes;
}

bool makeLastModified(time_t lastWrite, char* output, size_t outputBytes) {
    if (lastWrite <= 0) return false;
    struct tm utcTime;
    if (gmtime_r(&lastWrite, &utcTime) == nullptr) return false;
    return strftime(output, outputBytes, "%a, %d %b %Y %H:%M:%S GMT", &utcTime) != 0;
}

bool weakTagEquals(const char* candidate, size_t candidateBytes, const char* expected) {
    while (candidateBytes > 0 && (*candidate == ' ' || *candidate == '\t')) {
        ++candidate;
        --candidateBytes;
    }
    while (candidateBytes > 0 && (candidate[candidateBytes - 1] == ' ' || candidate[candidateBytes - 1] == '\t')) {
        --candidateBytes;
    }
    if (candidateBytes == 1 && candidate[0] == '*') return true;
    if (candidateBytes >= 2 && candidate[0] == 'W' && candidate[1] == '/') {
        candidate += 2;
        candidateBytes -= 2;
    }
    const char* expectedOpaque = (expected[0] == 'W' && expected[1] == '/') ? expected + 2 : expected;
    return strlen(expectedOpaque) == candidateBytes && memcmp(candidate, expectedOpaque, candidateBytes) == 0;
}

bool ifNoneMatch(const RequestView& request, const char* entityTag) {
    if (entityTag == nullptr || entityTag[0] == '\0') return false;
    char header[384] = {};
    if (request.copyHeaderValue("If-None-Match", header, sizeof(header)) != Status::Ok || header[0] == '\0') {
        return false;
    }
    const char* item = header;
    while (*item != '\0') {
        while (*item == ' ' || *item == '\t' || *item == ',') ++item;
        const char* end = item;
        while (*end != '\0' && *end != ',') ++end;
        if (weakTagEquals(item, static_cast<size_t>(end - item), entityTag)) return true;
        item = (*end == ',') ? end + 1 : end;
    }
    return false;
}

bool ifModifiedSince(const RequestView& request, const char* lastModified) {
    if (lastModified == nullptr || lastModified[0] == '\0') return false;
    char header[64] = {};
    return request.copyHeaderValue("If-Modified-Since", header, sizeof(header)) == Status::Ok &&
           strcmp(header, lastModified) == 0;
}

Status sendError(ResponseWriter& response, const char* status, const char* message) {
    const Status setStatus = response.setStatus(status);
    const Status setType = response.setContentType("text/plain; charset=utf-8");
    const Status setCache = response.setHeader("Cache-Control", "no-store");
    const Status setNoSniff = response.setHeader("X-Content-Type-Options", "nosniff");
    if (setStatus != Status::Ok) return setStatus;
    if (setType != Status::Ok) return setType;
    if (setCache != Status::Ok) return setCache;
    if (setNoSniff != Status::Ok) return setNoSniff;
    const Status sent = response.sendText(message);
    if (sent != Status::Ok) return sent;
    if (strcmp(status, "404 Not Found") == 0) return Status::NotFound;
    if (strcmp(status, "413 Payload Too Large") == 0) return Status::BufferTooSmall;
    if (strcmp(status, "400 Bad Request") == 0 || strcmp(status, "414 URI Too Long") == 0) {
        return Status::InvalidArgument;
    }
    return Status::IdFError;
}

bool safeHeaderValue(const char* value) {
    if (value == nullptr) return true;
    for (const unsigned char* cursor = reinterpret_cast<const unsigned char*>(value); *cursor != 0; ++cursor) {
        if (*cursor == '\r' || *cursor == '\n' || (*cursor < 0x20 && *cursor != '\t') || *cursor == 0x7f) {
            return false;
        }
    }
    return true;
}

bool addHeader(ResponseWriter& response, const char* name, const char* value) {
    return value == nullptr || value[0] == '\0' ||
           (safeHeaderValue(value) && response.setHeader(name, value) == Status::Ok);
}

}  // namespace

Status serveStaticFile(const RequestView& request,
                       ResponseWriter& response,
                       fs::FS& filesystem,
                       const StaticFileOptions& options) {
    if (request.uri() == nullptr || options.urlPrefix == nullptr || options.filesystemRoot == nullptr ||
        options.chunkBytes == 0 || options.chunkBytes > response.maxChunkBytes() ||
        !validBasePath(options.urlPrefix, true) || !validBasePath(options.filesystemRoot, true) ||
        (options.defaultDocument != nullptr && options.defaultDocument[0] != '\0' &&
         !validBasePath(options.defaultDocument, false))) {
        return sendError(response, "500 Internal Server Error", "Invalid static-file configuration");
    }

    char logicalPath[kMaxUrlPathBytes];
    if (!decodeUrlPath(request.uri(), logicalPath, sizeof(logicalPath))) {
        return sendError(response, "400 Bad Request", "Invalid URL path");
    }
    char prefix[kMaxUrlPathBytes];
    const size_t prefixBytes = strlen(options.urlPrefix);
    if (prefixBytes >= sizeof(prefix)) return sendError(response, "414 URI Too Long", "URL prefix is too long");
    memcpy(prefix, options.urlPrefix, prefixBytes + 1);
    trimTrailingSlash(prefix);

    size_t prefixLength = strlen(prefix);
    const bool rootPrefix = prefixLength == 1 && prefix[0] == '/';
    if (!rootPrefix && (!startsWith(logicalPath, prefix) ||
                        (logicalPath[prefixLength] != '\0' && logicalPath[prefixLength] != '/'))) {
        return sendError(response, "404 Not Found", "Static file not found");
    }

    char relative[kMaxUrlPathBytes];
    const char* suffix = rootPrefix ? logicalPath : logicalPath + prefixLength;
    const size_t suffixBytes = strlen(suffix);
    if (suffixBytes >= sizeof(relative)) return sendError(response, "414 URI Too Long", "URL path is too long");
    memcpy(relative, suffix, suffixBytes + 1);
    bool directoryRequest = relative[0] == '\0' || relative[strlen(relative) - 1] == '/';
    if (directoryRequest && options.defaultDocument != nullptr && options.defaultDocument[0] != '\0' &&
        !appendDefaultDocument(relative, sizeof(relative), options.defaultDocument)) {
        return sendError(response, "414 URI Too Long", "Default document path is too long");
    }

    char filesystemPath[kMaxFilesystemPathBytes];
    if (!joinPath(options.filesystemRoot, relative, filesystemPath, sizeof(filesystemPath))) {
        return sendError(response, "414 URI Too Long", "Mapped filesystem path is too long");
    }

    const bool gzipAccepted = options.servePrecompressedGzip &&
                              !hasGzipSuffix(relative) && acceptsGzip(request);
    bool compressed = false;
    File file;
    if (gzipAccepted && strlen(filesystemPath) + 3 < sizeof(filesystemPath)) {
        char gzipPath[kMaxFilesystemPathBytes];
        const size_t pathBytes = strlen(filesystemPath);
        memcpy(gzipPath, filesystemPath, pathBytes);
        memcpy(gzipPath + pathBytes, ".gz", 4);
        file = filesystem.open(gzipPath, "r");
        compressed = static_cast<bool>(file) && !file.isDirectory();
        if (file && !compressed) file.close();
    }
    if (!file) file = filesystem.open(filesystemPath, "r");

    if (file && file.isDirectory()) {
        file.close();
        if (options.defaultDocument == nullptr || options.defaultDocument[0] == '\0' ||
            !appendDefaultDocument(relative, sizeof(relative), options.defaultDocument) ||
            !joinPath(options.filesystemRoot, relative, filesystemPath, sizeof(filesystemPath))) {
            return sendError(response, "404 Not Found", "Directory listing is disabled");
        }
        file = filesystem.open(filesystemPath, "r");
        compressed = false;
        if (!file && gzipAccepted && strlen(filesystemPath) + 3 < sizeof(filesystemPath)) {
            char gzipPath[kMaxFilesystemPathBytes];
            const size_t pathBytes = strlen(filesystemPath);
            memcpy(gzipPath, filesystemPath, pathBytes);
            memcpy(gzipPath + pathBytes, ".gz", 4);
            file = filesystem.open(gzipPath, "r");
            compressed = static_cast<bool>(file) && !file.isDirectory();
        }
    }

    if (!file && options.spaFallback && options.defaultDocument != nullptr &&
        options.defaultDocument[0] != '\0' && !hasExtension(logicalPath)) {
        const char* defaultDocument = options.defaultDocument;
        while (*defaultDocument == '/') ++defaultDocument;
        if (strlen(defaultDocument) >= sizeof(relative)) {
            return sendError(response, "414 URI Too Long", "SPA fallback path is too long");
        }
        strcpy(relative, defaultDocument);
        if (!joinPath(options.filesystemRoot, relative, filesystemPath, sizeof(filesystemPath))) {
            return sendError(response, "414 URI Too Long", "SPA fallback path is too long");
        }
        file = filesystem.open(filesystemPath, "r");
        compressed = false;
        if (!file && gzipAccepted && strlen(filesystemPath) + 3 < sizeof(filesystemPath)) {
            char gzipPath[kMaxFilesystemPathBytes];
            const size_t pathBytes = strlen(filesystemPath);
            memcpy(gzipPath, filesystemPath, pathBytes);
            memcpy(gzipPath + pathBytes, ".gz", 4);
            file = filesystem.open(gzipPath, "r");
            compressed = static_cast<bool>(file) && !file.isDirectory();
        }
    }

    if (!file || file.isDirectory()) {
        diagnostics::trace("FILE_OPEN_FAIL", request.socket, 404,
                           0, 0, filesystemPath);
        if (file) file.close();
        if (!gzipAccepted && options.servePrecompressedGzip && !hasGzipSuffix(relative) &&
            hasGzipSibling(filesystem, filesystemPath)) {
            diagnostics::trace("FILE_REPRESENTATION_REJECT", request.socket, 406,
                               0, 0, filesystemPath);
            return sendError(response, "406 Not Acceptable", "Client does not accept the available gzip representation");
        }
        return sendError(response, "404 Not Found", "Static file not found");
    }

    const size_t fileBytes = file.size();
    diagnostics::trace("FILE_OPEN_OK", request.socket, compressed ? 1 : 0,
                       fileBytes, options.chunkBytes, filesystemPath);
    if (fileBytes > response.maxResponseBytes()) {
        diagnostics::trace("FILE_SIZE_REJECT", request.socket, 413, fileBytes,
                           response.maxResponseBytes(), filesystemPath);
        file.close();
        return sendError(response, "413 Payload Too Large", "Static file exceeds configured response limit");
    }

    char entityTag[48] = {};
    char lastModified[40] = {};
    time_t lastWrite = 0;
    bool hasTag = false;
    if (options.validator == StaticFileValidator::ContentHash) {
        hasTag = calculateContentTag(file, fileBytes, entityTag, sizeof(entityTag));
        if (!hasTag) {
            file.close();
            return sendError(response, "500 Internal Server Error", "Static file validator read failed");
        }
    } else if (options.validator == StaticFileValidator::FileMetadata) {
        hasTag = makeMetadataTag(file, fileBytes, entityTag, sizeof(entityTag), &lastWrite);
    }
    if (options.validator != StaticFileValidator::Disabled && lastWrite == 0)
        lastWrite = file.getLastWrite();
    const bool hasLastModified = options.validator != StaticFileValidator::Disabled &&
                                 makeLastModified(lastWrite, lastModified, sizeof(lastModified));

    const char* contentType = options.contentTypeOverride;
    if (contentType == nullptr && options.contentTypeResolver != nullptr) {
        contentType = options.contentTypeResolver(logicalPath, options.contentTypeContext);
    }
    if (contentType == nullptr || contentType[0] == '\0') contentType = defaultContentType(relative);
    if (!safeHeaderValue(contentType)) {
        file.close();
        return sendError(response, "500 Internal Server Error", "Invalid static content type");
    }

    const char* cacheControl = options.cacheControl == nullptr || options.cacheControl[0] == '\0'
                                   ? "no-cache" : options.cacheControl;
    if (response.setContentType(contentType) != Status::Ok ||
        !addHeader(response, "Cache-Control", cacheControl) ||
        !addHeader(response, "Accept-Ranges", "none") ||
        !addHeader(response, "ETag", hasTag ? entityTag : nullptr) ||
        !addHeader(response, "Last-Modified", hasLastModified ? lastModified : nullptr) ||
        !addHeader(response, "Content-Disposition", options.contentDisposition) ||
        (options.servePrecompressedGzip && !addHeader(response, "Vary", "Accept-Encoding")) ||
        (options.addSecurityHeaders && !addHeader(response, "X-Content-Type-Options", "nosniff"))) {
        file.close();
        response.abort();
        return Status::IdFError;
    }

    char ifNoneMatchHeader[384] = {};
    const bool hasIfNoneMatch = request.copyHeaderValue("If-None-Match", ifNoneMatchHeader,
                                                        sizeof(ifNoneMatchHeader)) == Status::Ok &&
                                ifNoneMatchHeader[0] != '\0';
    if (options.validator != StaticFileValidator::Disabled &&
        ((hasIfNoneMatch && ifNoneMatch(request, hasTag ? entityTag : nullptr)) ||
         (!hasIfNoneMatch && ifModifiedSince(request, hasLastModified ? lastModified : nullptr)))) {
        if ((compressed && !addHeader(response, "Content-Encoding", "gzip")) ||
            response.setStatus("304 Not Modified") != Status::Ok) {
            file.close();
            response.abort();
            return Status::IdFError;
        }
        const Status result = response.send(nullptr, 0);
        file.close();
        return result;
    }

    if (request.method == HTTP_HEAD) {
        if (compressed && !addHeader(response, "Content-Encoding", "gzip")) {
            file.close();
            response.abort();
            return Status::IdFError;
        }
        const Status result = response.sendHeadResponse(fileBytes);
        file.close();
        return result;
    }

    if (fileBytes == 0) {
        if (compressed && !addHeader(response, "Content-Encoding", "gzip")) {
            file.close();
            response.abort();
            return Status::IdFError;
        }
        const Status result = response.send("", 0);
        file.close();
        return result;
    }

    uint8_t* buffer = static_cast<uint8_t*>(memory::allocatePsram(options.chunkBytes));
    if (buffer == nullptr) {
        diagnostics::trace("FILE_BUFFER_ALLOC_FAIL", request.socket,
                           static_cast<int>(Status::NoMemory), options.chunkBytes,
                           fileBytes, filesystemPath);
        file.close();
        response.abort();
        return Status::NoMemory;
    }
    diagnostics::traceAllocation("static_file_buffer", options.chunkBytes, buffer,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    diagnostics::trace("FILE_BUFFER_ALLOC_OK", request.socket, 0,
                       options.chunkBytes, fileBytes, filesystemPath);

    size_t sent = 0;
    // Read one chunk before sending headers. A failed initial flash read can
    // therefore still produce a real HTTP error response instead of an empty
    // DevTools entry with no status/headers.
    size_t count = file.read(buffer, fileBytes < options.chunkBytes ? fileBytes : options.chunkBytes);
    if (count == 0) {
        diagnostics::trace("FILE_FIRST_READ_FAIL", request.socket,
                           static_cast<int>(Status::IdFError), fileBytes, 0, filesystemPath);
        memory::releasePsram(buffer);
        file.close();
        return sendError(response, "500 Internal Server Error", "Static file read failed");
    }
    if (compressed && !addHeader(response, "Content-Encoding", "gzip")) {
        memory::releasePsram(buffer);
        file.close();
        response.abort();
        return Status::IdFError;
    }
    while (count != 0) {
        const Status result = response.sendChunk(buffer, count);
        if (result != Status::Ok) {
            memory::releasePsram(buffer);
            file.close();
            return result;
        }
        sent += count;
        if (sent >= fileBytes) break;
        const size_t remaining = fileBytes - sent;
        const size_t requested = remaining < options.chunkBytes ? remaining : options.chunkBytes;
        count = file.read(buffer, requested);
        if (count == 0) {
            memory::releasePsram(buffer);
            file.close();
            response.abort();
            return Status::IdFError;
        }
    }
    memory::releasePsram(buffer);
    file.close();
    const Status result = response.finishChunks();
    diagnostics::trace("FILE_STREAM_DONE", request.socket, static_cast<int>(result),
                       sent, fileBytes, filesystemPath);
    return result;
}

Status streamFile(ResponseWriter& response,
                      fs::FS& filesystem,
                      const char* path,
                      const char* contentType,
                      size_t chunkBytes) {
    if (path == nullptr || contentType == nullptr || chunkBytes == 0 || path[0] != '/' ||
        hasUnsafeSegment(path) || strchr(path, '\\') != nullptr ||
        chunkBytes > response.maxChunkBytes()) {
        return Status::InvalidArgument;
    }
    File file = filesystem.open(path, "r");
    if (!file || file.isDirectory()) {
        diagnostics::trace("FILE_OPEN_FAIL", -1, 404, 0, 0, path);
        if (file) file.close();
        return sendError(response, "404 Not Found", "Static file not found");
    }
    const size_t fileBytes = file.size();
    diagnostics::trace("FILE_OPEN_OK", -1, 0, fileBytes,
                       chunkBytes, path);
    if (fileBytes > response.maxResponseBytes()) {
        file.close();
        return sendError(response, "413 Payload Too Large", "Static file exceeds configured response limit");
    }
    if (response.setContentType(contentType) != Status::Ok ||
        response.setHeader("Cache-Control", "no-cache") != Status::Ok ||
        response.setHeader("Accept-Ranges", "none") != Status::Ok) {
        file.close();
        response.abort();
        return Status::IdFError;
    }
    if (fileBytes == 0) {
        const Status result = response.send("", 0);
        file.close();
        return result;
    }
    uint8_t* buffer = static_cast<uint8_t*>(memory::allocatePsram(chunkBytes));
    if (buffer == nullptr) {
        diagnostics::trace("FILE_BUFFER_ALLOC_FAIL", -1,
                           static_cast<int>(Status::NoMemory), chunkBytes,
                           fileBytes, path);
        file.close();
        response.abort();
        return Status::NoMemory;
    }
    diagnostics::traceAllocation("static_file_buffer_legacy", chunkBytes, buffer,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    diagnostics::trace("FILE_BUFFER_ALLOC_OK", -1, 0,
                       chunkBytes, fileBytes, path);
    size_t sent = 0;
    size_t count = file.read(buffer, fileBytes < chunkBytes ? fileBytes : chunkBytes);
    if (count == 0) {
        diagnostics::trace("FILE_FIRST_READ_FAIL", -1,
                           static_cast<int>(Status::IdFError), fileBytes, 0, path);
        memory::releasePsram(buffer);
        file.close();
        return sendError(response, "500 Internal Server Error", "Static file read failed");
    }
    while (count != 0) {
        const Status result = response.sendChunk(buffer, count);
        if (result != Status::Ok) {
            memory::releasePsram(buffer);
            file.close();
            return result;
        }
        sent += count;
        if (sent >= fileBytes) break;
        const size_t remaining = fileBytes - sent;
        count = file.read(buffer, remaining < chunkBytes ? remaining : chunkBytes);
        if (count == 0) {
            memory::releasePsram(buffer);
            file.close();
            response.abort();
            return Status::IdFError;
        }
    }
    memory::releasePsram(buffer);
    file.close();
    const Status result = response.finishChunks();
    diagnostics::trace("FILE_STREAM_DONE", -1, static_cast<int>(result),
                       sent, fileBytes, path);
    return result;
}

}  // namespace async_https
