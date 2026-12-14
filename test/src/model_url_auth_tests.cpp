// The access token rides only on model URLs under the configured API origin.
// A preset's `model_url` is untrusted: a crafted one must not receive it.

#include "Processor.h"

#include <gtest/gtest.h>

namespace {

const juce::String kOrigin = "https://www.tone3000.com";
const juce::String kToken = "tok";
const juce::String kBearer = "Authorization: Bearer tok";

juce::String headerFor(const juce::String& url) {
  return TONE3000Processor::authorizationHeaderFor(url, kToken, kOrigin);
}

}  // namespace

TEST(ModelUrlAuthTest, ApiDownloadUrlGetsTheToken) {
  EXPECT_EQ(headerFor("https://www.tone3000.com/api/v1/models/42/download/a.nam"), kBearer);
  EXPECT_EQ(headerFor("HTTPS://WWW.TONE3000.COM/api/v1/models/42/download/a.nam"), kBearer);
}

TEST(ModelUrlAuthTest, BareDomainOfAWwwOriginGetsTheToken) {
  // tone3000.com redirects to www; older URLs may carry the bare domain.
  EXPECT_EQ(headerFor("https://tone3000.com/api/v1/models/42/download/a.nam"), kBearer);
  EXPECT_EQ(TONE3000Processor::authorizationHeaderFor("https://www.tone3000.com/api/v1/m", kToken,
                                                      "https://www.tone3000.com/"),
            kBearer);
}

TEST(ModelUrlAuthTest, OtherHostsGetNothing) {
  EXPECT_EQ(headerFor("https://attacker.example/x.nam"), "");
  EXPECT_EQ(headerFor("https://www.tone3000.com.attacker.example/x.nam"), "");
  EXPECT_EQ(headerFor("https://tone3000.com.attacker.example/x.nam"), "");
  EXPECT_EQ(headerFor("https://wwwtone3000.com/x.nam"), "");
  EXPECT_EQ(headerFor("https://abc.supabase.co/storage/v1/object/public/models/a.nam"), "");
}

TEST(ModelUrlAuthTest, UserinfoAndPortTricksGetNothing) {
  // juce::URL reads the host of both as www.tone3000.com.
  EXPECT_EQ(headerFor("https://www.tone3000.com:443@attacker.example/x.nam"), "");
  EXPECT_EQ(headerFor("https://www.tone3000.com@attacker.example/x.nam"), "");
  EXPECT_EQ(headerFor("https://www.tone3000.com:8443/x.nam"), "");
}

TEST(ModelUrlAuthTest, PlainHttpGetsNothing) {
  EXPECT_EQ(headerFor("http://www.tone3000.com/api/v1/models/42/download/a.nam"), "");
}

TEST(ModelUrlAuthTest, NoTokenOrNoOriginSendsNothing) {
  const juce::String api = "https://www.tone3000.com/api/v1/models/42/download/a.nam";
  EXPECT_EQ(TONE3000Processor::authorizationHeaderFor(api, "", kOrigin), "");
  EXPECT_EQ(TONE3000Processor::authorizationHeaderFor(api, kToken, ""), "");
  EXPECT_EQ(TONE3000Processor::authorizationHeaderFor("/api/v1/x", kToken, ""), "");
  EXPECT_EQ(headerFor("https://www.tone3000.com"), "");
}

TEST(ModelUrlAuthTest, LocalDevOriginMatchesItself) {
  EXPECT_EQ(TONE3000Processor::authorizationHeaderFor("http://localhost:3000/api/v1/m", kToken,
                                                      "http://localhost:3000"),
            kBearer);
  EXPECT_EQ(TONE3000Processor::authorizationHeaderFor("http://localhost:30001/api/v1/m", kToken,
                                                      "http://localhost:3000"),
            "");
}
