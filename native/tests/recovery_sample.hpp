// Domain: authentication
// Node 版で作った値。Node 版は消したので、直すときはここを直す。
#pragma once
inline constexpr auto recovery_sample = R"node({
  "challenge": "HAUdT96y-JUxxmg_BAWwOYFigIQ2IiD2JyTmcLH9rEY",
  "response": {
    "id": "DZGVQzNOb5z1bODLilCgcITXBRyYPWl6pgVAjtwlv3E",
    "rawId": "DZGVQzNOb5z1bODLilCgcITXBRyYPWl6pgVAjtwlv3E",
    "type": "public-key",
    "clientExtensionResults": {},
    "response": {
      "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiSEFVZFQ5NnktSlV4eG1nX0JBV3dPWUZpZ0lRMklpRDJKeVRtY0xIOXJFWSJ9",
      "attestationObject": "o2NmbXRkbm9uZWhhdXRoRGF0YVikSZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2NdAAAAAAAAAAAAAAAAAAAAAAAAAAAAIA2RlUMzTm-c9Wzgy4pQoHCE1wUcmD1peqYFQI7cJb9xpQECAyYgASFYIL0b-O3fO9Z82I3mk1-yZIvCvFgzMWz1m61u4RlFmBMLIlgg6tLmYW5KSulTdqBi2EX7QlEkUizPyj5EDtV-KvWKTGJnYXR0U3RtdKA",
      "transports": [
        "internal"
      ]
    }
  }
})node";
