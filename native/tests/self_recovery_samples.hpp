// Domain: authentication
// Node 版で作った値。Node 版は消したので、直すときはここを直す。
#pragma once
inline constexpr auto self_recovery_samples = R"node([
  {
    "create": "vWWH6jAHeDuSSkTr_EY-95aowniV-0jteKXXgSjEiAo",
    "confirm": "LdfnKwuZpXepFs4tCQVdD5U0A1QKYRoITPLUBoC8wcs",
    "registration": {
      "id": "wug_q4_Meq_QElnIenqNNp3He3254Md5WIZ-Zf0-KIA",
      "rawId": "wug_q4_Meq_QElnIenqNNp3He3254Md5WIZ-Zf0-KIA",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoidldXSDZqQUhlRHVTU2tUcl9FWS05NWFvd25pVi0wanRlS1hYZ1NqRWlBbyJ9",
        "attestationObject": "o2NmbXRkbm9uZWhhdXRoRGF0YVikSZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2NdAAAAAAAAAAAAAAAAAAAAAAAAAAAAIMLoP6uPzHqv0BJZyHp6jTadx3t9ueDHeViGfmX9PiiApQECAyYgASFYILMCAo3bbzehlUby6-sJkN7gcCm5aVULBYf5myTmSCefIlggVZueBJx_RNNmGcoOnD_I-Le2nv5aqqY4iLLH9bXjKBFnYXR0U3RtdKA",
        "transports": [
          "internal"
        ]
      }
    },
    "assertion": {
      "id": "wug_q4_Meq_QElnIenqNNp3He3254Md5WIZ-Zf0-KIA",
      "rawId": "wug_q4_Meq_QElnIenqNNp3He3254Md5WIZ-Zf0-KIA",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uZ2V0Iiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiTGRmbkt3dVpwWGVwRnM0dENRVmRENVUwQTFRS1lSb0lUUExVQm9DOHdjcyJ9",
        "authenticatorData": "SZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2MdAAAAAQ",
        "signature": "MEQCICli7nmdr9XR2dpijGND5tpJIVZ43VNxeV2TsKLycUnwAiAtQbmdlZ_P6KlAoqe-0wAmLNcmhC0i0ViCnZLy3uQFRw"
      }
    }
  },
  {
    "create": "_VDubIQznmgXU7aQAubIQ1WHUM7EIT8JnxdJzpWQhjQ",
    "confirm": "EyK4ZlxW_Q9HihwbiuSHDaZdvTv_9Lp2nOhRNZIwJYg",
    "registration": {
      "id": "LIf1GyrWhE_BhX5p09WjIIzTDaX52HuBHCCxxkzculU",
      "rawId": "LIf1GyrWhE_BhX5p09WjIIzTDaX52HuBHCCxxkzculU",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiX1ZEdWJJUXpubWdYVTdhUUF1YklRMVdIVU03RUlUOEpueGRKenBXUWhqUSJ9",
        "attestationObject": "o2NmbXRkbm9uZWhhdXRoRGF0YViBSZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2NdAAAAAAAAAAAAAAAAAAAAAAAAAAAAICyH9Rsq1oRPwYV-adPVoyCM0w2l-dh7gRwgscZM3LpVpAEBAycgBiFYIDOvNZMoCeSBBjEX6sHfbCxNp5qfEh4nf7fhGvx9LmR4Z2F0dFN0bXSg",
        "transports": [
          "internal"
        ]
      }
    },
    "assertion": {
      "id": "LIf1GyrWhE_BhX5p09WjIIzTDaX52HuBHCCxxkzculU",
      "rawId": "LIf1GyrWhE_BhX5p09WjIIzTDaX52HuBHCCxxkzculU",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uZ2V0Iiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiRXlLNFpseFdfUTlIaWh3Yml1U0hEYVpkdlR2XzlMcDJuT2hSTlpJd0pZZyJ9",
        "authenticatorData": "SZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2MdAAAAAQ",
        "signature": "iyVqki20FmzONqbqmsLKrl3GhF2CklVxyTHRTOLGxHfB6Xk_PFwKcolb2DR_pGKEjeE8322JqkWp5wVHqqyfBA"
      }
    }
  },
  {
    "create": "iMf7-vSnoEQ_Uy770Aump4JYZXepll4IfgPZFsfl1Fw",
    "confirm": "OZdNUItIC1scgMJL7iucFpeqTknbe6eI795razhWUz8",
    "registration": {
      "id": "x7r77ByBM_vMc7XBl7l1TcqUIlM_EvjoUOoS-v9wu9M",
      "rawId": "x7r77ByBM_vMc7XBl7l1TcqUIlM_EvjoUOoS-v9wu9M",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiaU1mNy12U25vRVFfVXk3NzBBdW1wNEpZWlhlcGxsNElmZ1BaRnNmbDFGdyJ9",
        "attestationObject": "o2NmbXRkbm9uZWhhdXRoRGF0YVkBZ0mWDeWIDoxodDQXD2R2YFuP5K65ooYyx5lc87qDHZdjXQAAAAAAAAAAAAAAAAAAAAAAAAAAACDHuvvsHIEz-8xztcGXuXVNypQiUz8S-OhQ6hL6_3C706QBAwM5AQAgWQEAuWvASmcwISClD_sPUnntu5l5cCxajJ3B-WuynGpz-CSkF0yZpF8NIRcHHJU3q8nZ1fIm8KxAuYYaPtrjjk0-mPpc1DyPgWSDQvVDkc_wMQXvSAzsvCJ_b8x1FFsImRE6RbcaFF80VBgKFCzqzAFo0rgaGf7eCnxmpZ9kJEggZu_vETGpf8G7N_BWKDadkGXunjQZdxGtohh65k53OUl_HR_eQa_ERR0pJK-yXxiZLuHQUZC2ymhdWy1apwcl32FKckXW2s82VDtFhi0EjqsAxEAuW6uv9cexCXTc_bOuQwDqZ_n8Wp0wgNp2KFRoksV8B_XEIL-LlYAGRE9-4-iV3yFDAQABZ2F0dFN0bXSg",
        "transports": [
          "internal"
        ]
      }
    },
    "assertion": {
      "id": "x7r77ByBM_vMc7XBl7l1TcqUIlM_EvjoUOoS-v9wu9M",
      "rawId": "x7r77ByBM_vMc7XBl7l1TcqUIlM_EvjoUOoS-v9wu9M",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uZ2V0Iiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiT1pkTlVJdElDMXNjZ01KTDdpdWNGcGVxVGtuYmU2ZUk3OTVyYXpoV1V6OCJ9",
        "authenticatorData": "SZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2MdAAAAAQ",
        "signature": "Z2kw-dlon92Zogvgz9lKKm2Art9uxILwbnGImv57HU3KWM6312i68LBsXv0FOATXCSOfqKLV80RNzHpRfQZSyP-e49CilJENHzsKMOPdM1zd3TkM--A4KAMzUA-fZeR3SofVkxXFqv6J1-c0l_TpRSVUcENXgmpmBHSRFUhZKWo2R308KUfzUIiuLE1Cc3qrUKlwRZcDhR5oGH2-8XIcDZgjrdsMXjXUG2lS82BPhpDk2sKkAxp3uwC6uck2uelu8xZuEn29uUt8ZJJ5LEJX1TRpwPyQsmcmwYOkp3yh2ISIGPjPlO1PiUIlMshoW0EuElTRWY-h2RNIWrMyqTA_hw"
      }
    }
  }
])node";
