// Domain: authentication
#pragma once
// Node 版で作った値。Node 版は消したので、直すときはここを直す (公開データだけ)。
inline constexpr char device_proof_samples[] = R"json({
  "registration": "s43pHazvGCHhzWOoBkdR02YaI_3NvOAf8XmrizEYOT4",
  "login": "ZkqwbNE4nqQO_OP3SdLGyx-HIs6rQ5xDBww71jf_Emo",
  "nonce": "F5bpzNDHKQ7Hw7xQb96itX-pAyhfFXIAjAZIDYaPglw",
  "devicePublicKey": "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAECYGCgK3NMJ-KuNt7KYNstZybwvRuBb72KEj0EPPbVBrTvU_EJfG5aYggCe1omiJes7jAZGjsHDRnp0Y_05VAKw",
  "signature": "sT4z_fsH2wdpOUUsOAtvUBOrLAo1fKo0PXi5zoCqMBe8tL7dEo7wE1i7MYVvW4YpoYIFnv_7gFm20TnvBNQqKQ",
  "create": {
    "id": "Tt-xrfbQ_tbEydhhLYHI9cw2vM-s4vBXpZ7Aw9D_Nho",
    "rawId": "Tt-xrfbQ_tbEydhhLYHI9cw2vM-s4vBXpZ7Aw9D_Nho",
    "type": "public-key",
    "clientExtensionResults": {},
    "response": {
      "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiczQzcEhhenZHQ0hoeldPb0JrZFIwMllhSV8zTnZPQWY4WG1yaXpFWU9UNCJ9",
      "attestationObject": "o2NmbXRkbm9uZWhhdXRoRGF0YVikSZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2NdAAAAAAAAAAAAAAAAAAAAAAAAAAAAIE7fsa320P7WxMnYYS2ByPXMNrzPrOLwV6WewMPQ_zYapQECAyYgASFYIGW2rY4C_32m-hEhM78gvCa77xCwicadOraJeT8xtsMmIlggatwNQW_A3zoDCM6I8lX8emWCEUCzlpVEOJqOBpFHhiRnYXR0U3RtdKA",
      "transports": [
        "internal"
      ]
    }
  },
  "assertion": {
    "id": "Tt-xrfbQ_tbEydhhLYHI9cw2vM-s4vBXpZ7Aw9D_Nho",
    "rawId": "Tt-xrfbQ_tbEydhhLYHI9cw2vM-s4vBXpZ7Aw9D_Nho",
    "type": "public-key",
    "clientExtensionResults": {},
    "response": {
      "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uZ2V0Iiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiWmtxd2JORTRucVFPX09QM1NkTEd5eC1ISXM2clE1eERCd3c3MWpmX0VtbyJ9",
      "authenticatorData": "SZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2MdAAAAAQ",
      "signature": "MEUCIQD_XVPkaAScickkbPfrz2U0E1Rv1huk0FZ3sA5cJMIOAQIgMzO7-R36OPM0sJwgdQb9tjOh6Avrs3B7lbwHR0pc37I"
    }
  }
})json";
