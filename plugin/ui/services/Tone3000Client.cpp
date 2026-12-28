#include "Tone3000Client.h"

namespace t3k::ui {

// Tokens
std::optional<Tokens> Tokens::fromVar(const juce::var& v) {
  if (!v.isObject()) return std::nullopt;
  Tokens t;
  t.access = v["access_token"].toString();
  t.refresh = v["refresh_token"].toString();
  t.expiresAtMs = static_cast<juce::int64>(v["expires_at"]);
  if (t.access.isEmpty()) return std::nullopt;
  return t;
}

juce::var Tokens::toVar() const {
  auto* o = new juce::DynamicObject();
  o->setProperty("access_token", access);
  o->setProperty("refresh_token", refresh);
  o->setProperty("expires_at", expiresAtMs);
  return juce::var(o);
}

std::optional<Tokens> Tokens::fromTokenResponse(const juce::var& v, juce::int64 nowMs) {
  if (!v.isObject()) return std::nullopt;
  Tokens t;
  t.access = v["access_token"].toString();
  t.refresh = v["refresh_token"].toString();
  t.expiresAtMs = nowMs + static_cast<juce::int64>(static_cast<double>(v["expires_in"]) * 1000.0);
  if (t.access.isEmpty()) return std::nullopt;
  return t;
}

// Client
Tone3000Client::Tone3000Client(HttpTransport& http, UiPrefs& prefs, juce::String apiOrigin,
                               juce::String publishableKey)
    : http_(http), prefs_(prefs), origin_(std::move(apiOrigin)), key_(std::move(publishableKey)) {}

std::optional<Tokens> Tone3000Client::tokens() const {
  if (pendingRotation_ && prefs_.get(UiPrefs::kTokens) == pendingRotation_->previous)
    return pendingRotation_->next;
  return Tokens::fromVar(prefs_.getJson(UiPrefs::kTokens));
}

bool Tone3000Client::setTokens(const Tokens& tokens) {
  if (!prefs_.setJson(UiPrefs::kTokens, tokens.toVar())) return false;
  pendingRotation_.reset();
  if (onTokensUpdated) onTokensUpdated(tokens);
  return true;
}

void Tone3000Client::clearTokens() {
  prefs_.remove(UiPrefs::kTokens);
  if (prefs_.get(UiPrefs::kTokens).isEmpty()) pendingRotation_.reset();
}

bool Tone3000Client::keepRotationIfCurrent() {
  if (!pendingRotation_) return true;
  auto rotation = *pendingRotation_;
  const auto next = juce::JSON::toString(rotation.next.toVar(), true);
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (prefs_.replaceIfCurrent(UiPrefs::kTokens, rotation.previous, next)) {
      pendingRotation_.reset();
      return true;
    }
    // A busy store leaves the rotated pair usable in this editor.
    const auto current = prefs_.get(UiPrefs::kTokens);
    if (current == rotation.previous) return true;
    // An older request can mark the same pair expired during refresh.
    // Retry against that snapshot, still respecting sign-out and other hosts.
    const auto before = Tokens::fromVar(juce::JSON::parse(rotation.previous));
    const auto after = Tokens::fromVar(juce::JSON::parse(current));
    if (!before || !after || before->refresh != after->refresh || before->access != after->access) {
      pendingRotation_.reset();
      return false;
    }
    rotation.previous = current;
    pendingRotation_ = rotation;
  }
  return true;
}

void Tone3000Client::getAccessToken(Reply<juce::String> reply) {
  if (pendingRotation_ && refreshWaiters_.empty() && !retrySave_.pending()) keepRotationIfCurrent();
  auto stored = tokens();
  // Near expiry: another host may already have refreshed; take its pair.
  if (stored && !fresh(*stored)) {
    prefs_.sync();
    stored = tokens();
  }
  if (!stored) {
    if (onAuthRequired) onAuthRequired();
    reply(Result<juce::String>::fail("not_authenticated"));
    return;
  }
  if (fresh(*stored)) {
    reply(Result<juce::String>::ok(stored->access));
    return;
  }
  const bool inFlight = !refreshWaiters_.empty();
  refreshWaiters_.push_back(std::move(reply));
  if (!inFlight) refresh(stored->refresh);
}

void Tone3000Client::refresh(const juce::String& refreshToken) {
  // Keep the expected snapshot stable if a 401 forces a second rotation
  // before the first one has reached disk.
  retrySave_.cancel();
  juce::StringPairArray form;
  form.set("grant_type", "refresh_token");
  form.set("refresh_token", refreshToken);
  form.set("client_id", key_);
  postTokenForm(form, [this, refreshToken, previous = prefs_.get(UiPrefs::kTokens)](Result<Tokens> result) {
    if (result) {
      pendingRotation_ = Rotation{previous, *result};
      if (!keepRotationIfCurrent()) {
        const auto theirs = tokens();
        if (!theirs || !fresh(*theirs))
          return settleRefresh(Result<juce::String>::fail("token_refresh_failed"));
        if (onTokensUpdated) onTokensUpdated(*theirs);
        return settleRefresh(Result<juce::String>::ok(theirs->access));
      }
      if (pendingRotation_) {
        retrySave_.start(1000, [this] { keepRotationIfCurrent(); });
        if (prefs_.onWriteFailed) prefs_.onWriteFailed();
      }
      if (onTokensUpdated) onTokensUpdated(*result);
      settleRefresh(Result<juce::String>::ok(result->access));
      return;
    }
    // If another host rotated the pair meanwhile, ours was stale: theirs is
    // the live one.
    const bool rejected = result.error != "token_refresh_failed";
    prefs_.sync();
    if (const auto theirs = tokens(); theirs && theirs->refresh != refreshToken) {
      if (fresh(*theirs)) settleRefresh(Result<juce::String>::ok(theirs->access));
      else if (rejected) refresh(theirs->refresh);  // the waiters stay queued
      else settleRefresh(Result<juce::String>::fail("token_refresh_failed"));
      return;
    }
    // No verdict from the server (offline, 5xx, a proxy page): keep the
    // session and try again on the next call.
    if (!rejected) {
      settleRefresh(Result<juce::String>::fail("token_refresh_failed"));
      return;
    }
    // Rejected: the session is gone.
    clearTokens();
    if (onAuthRequired) onAuthRequired();
    settleRefresh(Result<juce::String>::fail("token_refresh_failed"));
  });
}

void Tone3000Client::settleRefresh(Result<juce::String> result) {
  auto waiters = std::move(refreshWaiters_);
  refreshWaiters_.clear();
  for (auto& w : waiters) w(result);
}

void Tone3000Client::exchangeCode(const juce::String& code, const juce::String& codeVerifier,
                                  const juce::String& redirectUri, Reply<Tokens> reply) {
  juce::StringPairArray form;
  form.set("grant_type", "authorization_code");
  form.set("code", code);
  form.set("code_verifier", codeVerifier);
  form.set("redirect_uri", redirectUri);
  form.set("client_id", key_);
  postTokenForm(form, [cb = std::move(reply)](Result<Tokens> result) {
    // The web reported the server's error code, else token_exchange_failed.
    if (!result && result.error == "token_refresh_failed") result.error = "token_exchange_failed";
    cb(std::move(result));
  });
}

std::optional<DeviceAuthorization> DeviceAuthorization::fromVar(const juce::var& v) {
  if (!v.isObject()) return std::nullopt;
  DeviceAuthorization d;
  d.deviceCode = v["device_code"].toString();
  d.userCode = v["user_code"].toString();
  d.verificationUri = v["verification_uri"].toString();
  d.verificationUriComplete = v["verification_uri_complete"].toString();
  if (d.deviceCode.isEmpty() || d.userCode.isEmpty() || d.verificationUri.isEmpty()) return std::nullopt;
  if (d.verificationUriComplete.isEmpty()) d.verificationUriComplete = d.verificationUri;
  d.expiresInS = static_cast<int>(v.getProperty("expires_in", d.expiresInS));
  d.intervalS = juce::jmax(1, static_cast<int>(v.getProperty("interval", d.intervalS)));
  return d;
}

void Tone3000Client::requestDeviceAuthorization(Reply<DeviceAuthorization> reply) {
  juce::StringPairArray form;
  form.set("client_id", key_);
  postForm("/api/v1/oauth/device_authorization", form, [cb = std::move(reply)](HttpResponse response) {
    if (!response.ok()) {
      const auto err = response.json()["error"].toString();
      cb(Result<DeviceAuthorization>::fail(err.isNotEmpty() ? err : juce::String("device_authorization_failed")));
      return;
    }
    if (auto d = DeviceAuthorization::fromVar(response.json())) cb(Result<DeviceAuthorization>::ok(*d));
    else cb(Result<DeviceAuthorization>::fail("device_authorization_failed"));
  });
}

void Tone3000Client::pollDeviceToken(const juce::String& deviceCode, Reply<Tokens> reply) {
  juce::StringPairArray form;
  form.set("grant_type", "urn:ietf:params:oauth:grant-type:device_code");
  form.set("device_code", deviceCode);
  form.set("client_id", key_);
  postTokenForm(form, std::move(reply));
}

void Tone3000Client::postForm(const juce::String& path, const juce::StringPairArray& form,
                              std::function<void(HttpResponse)> onDone) {
  HttpRequest request;
  request.url = juce::URL(origin_ + path);
  request.method = "POST";
  request.contentType = "application/x-www-form-urlencoded";
  juce::StringArray pairs;
  for (const auto& key : form.getAllKeys())
    pairs.add(juce::URL::addEscapeChars(key, true) + "=" + juce::URL::addEscapeChars(form[key], true));
  request.body = pairs.joinIntoString("&");
  http_.send(std::move(request), [self = juce::WeakReference<Tone3000Client>(this), fin = std::move(onDone)](
                                     HttpResponse response) {
    if (self != nullptr) fin(std::move(response));
  });
}

void Tone3000Client::postTokenForm(const juce::StringPairArray& form, Reply<Tokens> reply) {
  postForm("/api/v1/oauth/token", form, [self = juce::WeakReference<Tone3000Client>(this), cb = std::move(reply)](
                                            HttpResponse response) {
    if (self == nullptr) return;
    if (!response.ok()) {
      // Only a 4xx with a JSON body is the server's verdict (OAuth `error`,
      // or Supabase's `error_code`). No response, 5xx, 408, 429 and non-JSON
      // bodies (a proxy or captive portal) are transport failures.
      const auto body = response.json();
      const bool verdict = response.status >= 400 && response.status < 500 && response.status != 408 &&
                           response.status != 429 && body.isObject();
      auto err = body["error"].toString();
      if (err.isEmpty()) err = body["error_code"].toString();
      if (err.isEmpty()) err = "token_rejected";
      cb(Result<Tokens>::fail(verdict ? err : juce::String("token_refresh_failed")));
      return;
    }
    if (auto tokens = Tokens::fromTokenResponse(response.json(), self->now()))
      cb(Result<Tokens>::ok(*tokens));
    else
      cb(Result<Tokens>::fail("token_refresh_failed"));
  });
}

void Tone3000Client::bearerRequest(const juce::String& path, const juce::String& method,
                                   const juce::String& jsonBody, const juce::String& token, int timeoutMs,
                                   std::function<void(HttpResponse)> onDone) {
  HttpRequest request;
  request.url = juce::URL(origin_ + path);
  request.method = method;
  request.headers.set("Authorization", "Bearer " + token);
  if (jsonBody.isNotEmpty() || method == "PUT") request.contentType = "application/json";
  request.body = jsonBody;
  if (timeoutMs > 0) request.timeoutMs = timeoutMs;
  http_.send(std::move(request), std::move(onDone));
}

void Tone3000Client::anonymousRequest(const juce::String& path, const juce::StringPairArray& headers,
                                      std::function<void(HttpResponse)> onDone) {
  HttpRequest request;
  request.url = juce::URL(origin_ + path);
  request.headers = headers;
  http_.send(std::move(request), std::move(onDone));
}

void Tone3000Client::fetch(const juce::String& path, const juce::String& method, const juce::String& jsonBody,
                           Reply<HttpResponse> reply, int timeoutMs) {
  getAccessToken([self = juce::WeakReference<Tone3000Client>(this), path, method, jsonBody, timeoutMs,
                  cb = std::move(reply)](Result<juce::String> token) mutable {
    if (self == nullptr) return;
    if (!token) {
      cb(Result<HttpResponse>::fail(token.error));
      return;
    }
    self->bearerRequest(path, method, jsonBody, *token, timeoutMs,
                        [self, path, method, jsonBody, timeoutMs, sent = *token, cb](HttpResponse first) {
      if (self == nullptr) return;
      if (first.status != 401) {
        cb(Result<HttpResponse>::ok(std::move(first)));
        return;
      }
      // Only expire the rejected token. Another request in this editor
      // or a different host may already have rotated it.
      auto stored = self->tokens();
      if (!stored) {
        cb(Result<HttpResponse>::ok(std::move(first)));
        return;
      }
      if (stored->access == sent) {
        const auto previous = self->prefs_.get(UiPrefs::kTokens);
        stored->expiresAtMs = 0;
        if (self->pendingRotation_ && previous == self->pendingRotation_->previous) {
          self->pendingRotation_->next = *stored;
        } else if (!self->prefs_.replaceIfCurrent(UiPrefs::kTokens, previous,
                                                 juce::JSON::toString(stored->toVar(), true))) {
          if (self->prefs_.get(UiPrefs::kTokens) == previous) {
            if (self->prefs_.onWriteFailed) self->prefs_.onWriteFailed();
            cb(Result<HttpResponse>::fail("token_refresh_failed"));
            return;
          }
          const auto current = self->tokens();
          if (current && self->fresh(*current) && self->onTokensUpdated) self->onTokensUpdated(*current);
        }
      }
      self->getAccessToken([self, path, method, jsonBody, timeoutMs, cb](Result<juce::String> fresh) {
        if (self == nullptr) return;
        if (!fresh) {
          cb(Result<HttpResponse>::fail(fresh.error));
          return;
        }
        self->bearerRequest(path, method, jsonBody, *fresh, timeoutMs, [self, cb](HttpResponse second) {
          if (self != nullptr) cb(Result<HttpResponse>::ok(std::move(second)));
        });
      });
    });
  });
}

void Tone3000Client::fetchOptionalAuth(const juce::String& path, juce::StringPairArray headers,
                                       Reply<HttpResponse> reply) {
  auto anonymous = [self = juce::WeakReference<Tone3000Client>(this), path, headers, reply] {
    if (self == nullptr) return;
    self->anonymousRequest(path, headers, [self, reply](HttpResponse r) {
      if (self != nullptr) reply(Result<HttpResponse>::ok(std::move(r)));
    });
  };
  if (!authenticated()) {
    anonymous();
    return;
  }
  // Extra headers ride on the Bearer request too.
  getAccessToken([self = juce::WeakReference<Tone3000Client>(this), path, headers, reply,
                  anonymous](Result<juce::String> token) {
    if (self == nullptr) return;
    if (!token) {
      anonymous();  // a dead session degrades to the public payload
      return;
    }
    HttpRequest request;
    request.url = juce::URL(self->origin_ + path);
    request.headers = headers;
    request.headers.set("Authorization", "Bearer " + *token);
    self->http_.send(std::move(request), [self, reply](HttpResponse r) {
      if (self != nullptr) reply(Result<HttpResponse>::ok(std::move(r)));
    });
  });
}

void Tone3000Client::getJson(const juce::String& path, juce::String label, Reply<juce::var> reply) {
  fetch(path, "GET", {}, [what = std::move(label), cb = std::move(reply)](Result<HttpResponse> r) {
    if (!r) {
      cb(Result<juce::var>::fail(r.error));
      return;
    }
    if (!r->ok()) {
      cb(Result<juce::var>::fail(what + " failed: " + juce::String(r->status)));
      return;
    }
    cb(Result<juce::var>::ok(r->json()));
  });
}

void Tone3000Client::postJson(const juce::String& path, const juce::String& jsonBody, juce::String label,
                              int timeoutMs, Reply<juce::var> reply) {
  fetch(
      path, "POST", jsonBody,
      [what = std::move(label), cb = std::move(reply)](Result<HttpResponse> r) {
        if (!r) return cb(Result<juce::var>::fail(r.error));
        if (!r->ok()) return cb(Result<juce::var>::fail(what + " failed: " + juce::String(r->status)));
        cb(Result<juce::var>::ok(r->json()));
      },
      timeoutMs);
}

void Tone3000Client::getUser(Reply<juce::var> reply) { getJson("/api/v1/user", "getUser", std::move(reply)); }

void Tone3000Client::getTone(int toneId, Reply<juce::var> reply) {
  getJson("/api/v1/tones/" + juce::String(toneId), "getTone", std::move(reply));
}

void Tone3000Client::setFavorite(int toneId, bool favorite, Reply<bool> reply) {
  const auto label = juce::String(favorite ? "favoriteTone" : "unfavoriteTone");
  fetch("/api/v1/tones/" + juce::String(toneId) + "/favorite", favorite ? "PUT" : "DELETE", {},
        [label, cb = std::move(reply)](Result<HttpResponse> r) {
          if (!r) return cb(Result<bool>::fail(r.error));
          if (!r->ok()) return cb(Result<bool>::fail(label + " failed: " + juce::String(r->status)));
          cb(Result<bool>::ok(true));
        });
}

void Tone3000Client::listTones(const juce::String& path, Reply<juce::var> reply) {
  getJson(path, "listTones", std::move(reply));
}

void Tone3000Client::listTrending(const juce::String& gear, Reply<juce::var> reply) {
  juce::String path = "/api/v1/tones/trending";
  if (gear.isNotEmpty()) path << "?gear=" << juce::URL::addEscapeChars(gear, true);
  fetchOptionalAuth(path, {}, [cb = std::move(reply)](Result<HttpResponse> r) {
    if (!r) return cb(Result<juce::var>::fail(r.error));
    if (!r->ok()) return cb(Result<juce::var>::fail("listTrending failed: " + juce::String(r->status)));
    cb(Result<juce::var>::ok(r->json()));
  });
}

void Tone3000Client::listTaxonomy(Taxonomy kind, const juce::String& query, int pageSize, Reply<juce::var> reply) {
  const char* endpoint = kind == Taxonomy::tags ? "tags" : kind == Taxonomy::makes ? "makes" : "users";
  juce::String path = "/api/v1/" + juce::String(endpoint) + "?page=1&page_size=" + juce::String(pageSize);
  if (query.isNotEmpty()) path << "&query=" << juce::URL::addEscapeChars(query, true);
  getJson(path, "list " + juce::String(endpoint), std::move(reply));
}

void Tone3000Client::listModels(int toneId, int pageSize, int architecture, Reply<juce::var> reply) {
  juce::String path = "/api/v1/models?tone_id=" + juce::String(toneId) + "&page=1&page_size=" + juce::String(pageSize);
  if (architecture >= 0) path << "&architecture=" << architecture;
  getJson(path, "listModels", std::move(reply));
}

void Tone3000Client::lookupModels(const juce::String& contentHash, int pageSize, Reply<juce::var> reply) {
  getJson("/api/v1/models/lookup?content_hash=" + juce::URL::addEscapeChars(contentHash, true) +
              "&page=1&page_size=" + juce::String(pageSize),
          "lookupModels", std::move(reply));
}

// Search by audio
void Tone3000Client::uploadAudio(const juce::String& filename, const juce::MemoryBlock& wav,
                                 std::function<void(float)> progress, Reply<juce::String> reply) {
  auto* mint = new juce::DynamicObject();
  const juce::var body(mint);
  mint->setProperty("kind", "audio");
  mint->setProperty("filename", filename);
  mint->setProperty("size_bytes", static_cast<juce::int64>(wav.getSize()));
  postJson("/api/v1/uploads", juce::JSON::toString(body, true), "createUpload", 0,
           [self = juce::WeakReference<Tone3000Client>(this), wav, progress = std::move(progress),
            cb = std::move(reply)](Result<juce::var> minted) mutable {
             if (self == nullptr) return;
             if (!minted) return cb(Result<juce::String>::fail(minted.error));
             const auto uploadId = (*minted)["upload_id"].toString();
             const auto url = (*minted)["url"].toString();
             if (uploadId.isEmpty() || url.isEmpty()) return cb(Result<juce::String>::fail("createUpload failed: no URL"));

             // Straight to storage, as signed: the URL goes out untouched
             // (re-escaping its query would break the signature), with the
             // headers the mint asked for and no Bearer.
             HttpRequest put;
             put.url = juce::URL::createWithoutParsing(url);
             put.method = (*minted)["method"].toString().isNotEmpty() ? (*minted)["method"].toString() : juce::String("PUT");
             bool typed = false;
             if (const auto* headers = (*minted)["headers"].getDynamicObject())
               for (const auto& header : headers->getProperties()) {
                 put.headers.set(header.name.toString(), header.value.toString());
                 typed = typed || header.name.toString().equalsIgnoreCase("Content-Type");
               }
             if (!typed) put.contentType = "audio/wav";
             put.data = std::move(wav);
             put.onSendProgress = std::move(progress);
             put.timeoutMs = kUploadTimeoutMs;
             self->http_.send(std::move(put), [self, uploadId, cb = std::move(cb)](HttpResponse sent) {
               if (self == nullptr) return;
               if (!sent.ok()) return cb(Result<juce::String>::fail("uploadAudio failed: " + juce::String(sent.status)));
               cb(Result<juce::String>::ok(uploadId));
             });
           });
}

void Tone3000Client::embedAudio(const juce::String& uploadId, Reply<juce::var> reply) {
  auto* audio = new juce::DynamicObject();
  audio->setProperty("upload_id", uploadId);
  auto* request = new juce::DynamicObject();
  const juce::var body(request);
  request->setProperty("audio", juce::var(audio));
  postJson("/api/v1/embeddings", juce::JSON::toString(body, true), "embedAudio", kEmbedTimeoutMs, std::move(reply));
}

void Tone3000Client::similarModels(const juce::String& jsonBody, Reply<juce::var> reply) {
  postJson("/api/v1/models/similar", jsonBody, "similarModels", 0, std::move(reply));
}

void Tone3000Client::fetchPluginVersion(const juce::String& deviceId, const juce::String& localVersion,
                                        Reply<juce::var> reply) {
  juce::StringPairArray headers;
  if (deviceId.isNotEmpty()) headers.set("X-Device-Id", deviceId);
  if (localVersion.isNotEmpty()) headers.set("X-Plugin-Version", localVersion);
#if JUCE_IOS
  headers.set("X-Plugin-Platform", "ios");
#elif JUCE_MAC
  headers.set("X-Plugin-Platform", "macos");
#elif JUCE_WINDOWS
  headers.set("X-Plugin-Platform", "windows");
#elif JUCE_LINUX
  headers.set("X-Plugin-Platform", "linux");
#endif
  fetchOptionalAuth("/api/v1/plugin/version", headers, [cb = std::move(reply)](Result<HttpResponse> r) {
    if (!r) return cb(Result<juce::var>::fail(r.error));
    if (!r->ok()) return cb(Result<juce::var>::fail("version check failed: " + juce::String(r->status)));
    cb(Result<juce::var>::ok(r->json()));
  });
}

}  // namespace t3k::ui
