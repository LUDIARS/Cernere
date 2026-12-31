// Domain: authentication
#pragma once
// Node 版で作った値。Node 版は消したので、直すときはここを直す。
inline constexpr char webauthn_samples[] = R"json([
  {
    "challenge": "zhc46F2bs7bfjxI8c3Nvj7udQH72LyRAhjFbRNWDrdc",
    "cose": "pQECAyYgASFYII5owDJB9R6prd9rtyg0NFF6vy6Q4H7DmLuKEK-hwSAuIlggmC-yXIYzLrJW11WLOh7n2HV-n41Qur8PIO7bQaGI5Zo",
    "none": {
      "id": "gbvTt_wVzdYGFogNmOtPx8YoAuMPKBFIsNkRsMJnrtI",
      "rawId": "gbvTt_wVzdYGFogNmOtPx8YoAuMPKBFIsNkRsMJnrtI",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiemhjNDZGMmJzN2JmanhJOGMzTnZqN3VkUUg3Mkx5UkFoakZiUk5XRHJkYyJ9",
        "attestationObject": "o2NmbXRkbm9uZWhhdXRoRGF0YVikSZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2NdAAAAAAAAAAAAAAAAAAAAAAAAAAAAIIG707f8Fc3WBhaIDZjrT8fGKALjDygRSLDZEbDCZ67SpQECAyYgASFYII5owDJB9R6prd9rtyg0NFF6vy6Q4H7DmLuKEK-hwSAuIlggmC-yXIYzLrJW11WLOh7n2HV-n41Qur8PIO7bQaGI5ZpnYXR0U3RtdKA",
        "transports": [
          "internal"
        ]
      }
    },
    "packed": {
      "id": "gbvTt_wVzdYGFogNmOtPx8YoAuMPKBFIsNkRsMJnrtI",
      "rawId": "gbvTt_wVzdYGFogNmOtPx8YoAuMPKBFIsNkRsMJnrtI",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiemhjNDZGMmJzN2JmanhJOGMzTnZqN3VkUUg3Mkx5UkFoakZiUk5XRHJkYyJ9",
        "attestationObject": "o2NmbXRmcGFja2VkaGF1dGhEYXRhWKRJlg3liA6MaHQ0Fw9kdmBbj-SuuaKGMseZXPO6gx2XY10AAAAAAAAAAAAAAAAAAAAAAAAAAAAggbvTt_wVzdYGFogNmOtPx8YoAuMPKBFIsNkRsMJnrtKlAQIDJiABIVggjmjAMkH1Hqmt32u3KDQ0UXq_LpDgfsOYu4oQr6HBIC4iWCCYL7JchjMuslbXVYs6HufYdX6fjVC6vw8g7ttBoYjlmmdhdHRTdG10omNhbGcmY3NpZ1hHMEUCIGcitZyOb5BY-TywTs6ZQPc1sgcJ_a0cYnmo_vR0P-lGAiEAh6siHYyRqzs1ssjL1VuMRxIlPUhhktNH2MXFmtRYJ_Q",
        "transports": [
          "internal"
        ]
      }
    },
    "assertion": {
      "id": "gbvTt_wVzdYGFogNmOtPx8YoAuMPKBFIsNkRsMJnrtI",
      "rawId": "gbvTt_wVzdYGFogNmOtPx8YoAuMPKBFIsNkRsMJnrtI",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uZ2V0Iiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiemhjNDZGMmJzN2JmanhJOGMzTnZqN3VkUUg3Mkx5UkFoakZiUk5XRHJkYyJ9",
        "authenticatorData": "SZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2MdAAAAAQ",
        "signature": "MEUCIAgZmQO65CDPP2H7ZOR49SkDxTkMpbcTw2k67naMEaCGAiEAnC98tOZLo_dt0mvpSR0zXoJS9_J-Cd9RAkD7a2Oz5wo"
      }
    },
    "framed": {
      "id": "gbvTt_wVzdYGFogNmOtPx8YoAuMPKBFIsNkRsMJnrtI",
      "rawId": "gbvTt_wVzdYGFogNmOtPx8YoAuMPKBFIsNkRsMJnrtI",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uZ2V0Iiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiemhjNDZGMmJzN2JmanhJOGMzTnZqN3VkUUg3Mkx5UkFoakZiUk5XRHJkYyIsImNyb3NzT3JpZ2luIjp0cnVlLCJ0b3BPcmlnaW4iOiJodHRwczovL2V4YW1wbGUub3JnIn0",
        "authenticatorData": "SZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2MdAAAAAg",
        "signature": "MEYCIQCfHRt4-25WYhLSS7b4rf-ZQyMdtgC7ioZ6AmJ6E3oTlQIhAOkGfJ-nhPNb0qJdvz_Ab0TPFW1NMg2Tu2cOk6SwjCRP"
      }
    },
    "other": {
      "id": "gbvTt_wVzdYGFogNmOtPx8YoAuMPKBFIsNkRsMJnrtI",
      "rawId": "gbvTt_wVzdYGFogNmOtPx8YoAuMPKBFIsNkRsMJnrtI",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiemhjNDZGMmJzN2JmanhJOGMzTnZqN3VkUUg3Mkx5UkFoakZiUk5XRHJkYyJ9",
        "attestationObject": "o2NmbXRrdW5zdXBwb3J0ZWRoYXV0aERhdGFYpEmWDeWIDoxodDQXD2R2YFuP5K65ooYyx5lc87qDHZdjXQAAAAAAAAAAAAAAAAAAAAAAAAAAACCBu9O3_BXN1gYWiA2Y60_HxigC4w8oEUiw2RGwwmeu0qUBAgMmIAEhWCCOaMAyQfUeqa3fa7coNDRRer8ukOB-w5i7ihCvocEgLiJYIJgvslyGMy6yVtdVizoe59h1fp-NULq_DyDu20GhiOWaZ2F0dFN0bXSg",
        "transports": [
          "internal"
        ]
      }
    }
  },
  {
    "challenge": "8OBozcI7LFpwdkrMVEivS1bESPbehb30dlxvit7kX4c",
    "cose": "pAEBAycgBiFYIL8viqdj2luaj69pCZH_t2Bja-f4mArSwIjoUNfAXEWA",
    "none": {
      "id": "psZJWurWp_ut1ppu2lrNks93NW3rHEMXBdxdvcCP2GY",
      "rawId": "psZJWurWp_ut1ppu2lrNks93NW3rHEMXBdxdvcCP2GY",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiOE9Cb3pjSTdMRnB3ZGtyTVZFaXZTMWJFU1BiZWhiMzBkbHh2aXQ3a1g0YyJ9",
        "attestationObject": "o2NmbXRkbm9uZWhhdXRoRGF0YViBSZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2NdAAAAAAAAAAAAAAAAAAAAAAAAAAAAIKbGSVrq1qf7rdaabtpazZLPdzVt6xxDFwXcXb3Aj9hmpAEBAycgBiFYIL8viqdj2luaj69pCZH_t2Bja-f4mArSwIjoUNfAXEWAZ2F0dFN0bXSg",
        "transports": [
          "internal"
        ]
      }
    },
    "packed": {
      "id": "psZJWurWp_ut1ppu2lrNks93NW3rHEMXBdxdvcCP2GY",
      "rawId": "psZJWurWp_ut1ppu2lrNks93NW3rHEMXBdxdvcCP2GY",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiOE9Cb3pjSTdMRnB3ZGtyTVZFaXZTMWJFU1BiZWhiMzBkbHh2aXQ3a1g0YyJ9",
        "attestationObject": "o2NmbXRmcGFja2VkaGF1dGhEYXRhWIFJlg3liA6MaHQ0Fw9kdmBbj-SuuaKGMseZXPO6gx2XY10AAAAAAAAAAAAAAAAAAAAAAAAAAAAgpsZJWurWp_ut1ppu2lrNks93NW3rHEMXBdxdvcCP2GakAQEDJyAGIVggvy-Kp2PaW5qPr2kJkf-3YGNr5_iYCtLAiOhQ18BcRYBnYXR0U3RtdKJjYWxnJ2NzaWdYQM-pdKyaZZXDpJT-ynTOfWOR5u9dgv0LVMcIzvdLs5VuazwddFZhJci5gfUB5YR7-Q39FF8UJHlfTYwYEHhi_QI",
        "transports": [
          "internal"
        ]
      }
    },
    "assertion": {
      "id": "psZJWurWp_ut1ppu2lrNks93NW3rHEMXBdxdvcCP2GY",
      "rawId": "psZJWurWp_ut1ppu2lrNks93NW3rHEMXBdxdvcCP2GY",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uZ2V0Iiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiOE9Cb3pjSTdMRnB3ZGtyTVZFaXZTMWJFU1BiZWhiMzBkbHh2aXQ3a1g0YyJ9",
        "authenticatorData": "SZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2MdAAAAAQ",
        "signature": "8S8koorwEX2AEJvDfSCQHEDmxd85twsJv77Vst-jmY4KYW_gtsEYPvdeF4fyPRs2qeEeP8iVoUC2aLKhnm2wDA"
      }
    },
    "framed": {
      "id": "psZJWurWp_ut1ppu2lrNks93NW3rHEMXBdxdvcCP2GY",
      "rawId": "psZJWurWp_ut1ppu2lrNks93NW3rHEMXBdxdvcCP2GY",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uZ2V0Iiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiOE9Cb3pjSTdMRnB3ZGtyTVZFaXZTMWJFU1BiZWhiMzBkbHh2aXQ3a1g0YyIsImNyb3NzT3JpZ2luIjp0cnVlLCJ0b3BPcmlnaW4iOiJodHRwczovL2V4YW1wbGUub3JnIn0",
        "authenticatorData": "SZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2MdAAAAAg",
        "signature": "FTv5v1H4QEPQFgctnOl8WS3s43q0fI5wwNq2FqNGWvk85TOnGQKDfGS1OSqkJ0Fr3Yi-HG2vK-7kn_BGTChsCQ"
      }
    },
    "other": {
      "id": "psZJWurWp_ut1ppu2lrNks93NW3rHEMXBdxdvcCP2GY",
      "rawId": "psZJWurWp_ut1ppu2lrNks93NW3rHEMXBdxdvcCP2GY",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiOE9Cb3pjSTdMRnB3ZGtyTVZFaXZTMWJFU1BiZWhiMzBkbHh2aXQ3a1g0YyJ9",
        "attestationObject": "o2NmbXRrdW5zdXBwb3J0ZWRoYXV0aERhdGFYgUmWDeWIDoxodDQXD2R2YFuP5K65ooYyx5lc87qDHZdjXQAAAAAAAAAAAAAAAAAAAAAAAAAAACCmxkla6tan-63Wmm7aWs2Sz3c1bescQxcF3F29wI_YZqQBAQMnIAYhWCC_L4qnY9pbmo-vaQmR_7dgY2vn-JgK0sCI6FDXwFxFgGdhdHRTdG10oA",
        "transports": [
          "internal"
        ]
      }
    }
  },
  {
    "challenge": "gbpkQP3YmzMKOJgBOzjkatkDvORfPk3Z4MiroAmlWEI",
    "cose": "pAEDAzkBACBZAQDRhP4L1aQ6PaCKY7RVofceowNebsEskfiPGl9bEu4GHQ53G1b70Atvxi5clWWigLzAdd1o3DSPeY4cVfAd8sE8lIjRT-uVA1IlzNGDFe9xN27V8D7GkAUfPuhw5GlF1eiVGrjC3E3qApxwfayZcL7soVcrVMKQru7OsCcm9WEpQRWdVGp93RBvTrhgVZeDFnUnBgZ1e0oFFRAp3M5HcpqYYCYkyOKNqfIcz8QRZlSYul-oeLT4R47KdcSstQHpQklYc5744CvMPiWOuPDWY37IrpEoDyuyxEtg4mHXOC3WcLDf0gvfVl98-NSMGcMl6974FHtN8vtBUXjm2zoatORPIUMBAAE",
    "none": {
      "id": "Pga9VWrA7RAKiiPEaZ3UoyjSkmRGMEIEAgyYQfHQabU",
      "rawId": "Pga9VWrA7RAKiiPEaZ3UoyjSkmRGMEIEAgyYQfHQabU",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiZ2Jwa1FQM1ltek1LT0pnQk96amthdGtEdk9SZlBrM1o0TWlyb0FtbFdFSSJ9",
        "attestationObject": "o2NmbXRkbm9uZWhhdXRoRGF0YVkBZ0mWDeWIDoxodDQXD2R2YFuP5K65ooYyx5lc87qDHZdjXQAAAAAAAAAAAAAAAAAAAAAAAAAAACA-Br1VasDtEAqKI8RpndSjKNKSZEYwQgQCDJhB8dBptaQBAwM5AQAgWQEA0YT-C9WkOj2gimO0VaH3HqMDXm7BLJH4jxpfWxLuBh0OdxtW-9ALb8YuXJVlooC8wHXdaNw0j3mOHFXwHfLBPJSI0U_rlQNSJczRgxXvcTdu1fA-xpAFHz7ocORpRdXolRq4wtxN6gKccH2smXC-7KFXK1TCkK7uzrAnJvVhKUEVnVRqfd0Qb064YFWXgxZ1JwYGdXtKBRUQKdzOR3KamGAmJMjijanyHM_EEWZUmLpfqHi0-EeOynXErLUB6UJJWHOe-OArzD4ljrjw1mN-yK6RKA8rssRLYOJh1zgt1nCw39IL31ZffPjUjBnDJeve-BR7TfL7QVF45ts6GrTkTyFDAQABZ2F0dFN0bXSg",
        "transports": [
          "internal"
        ]
      }
    },
    "packed": {
      "id": "Pga9VWrA7RAKiiPEaZ3UoyjSkmRGMEIEAgyYQfHQabU",
      "rawId": "Pga9VWrA7RAKiiPEaZ3UoyjSkmRGMEIEAgyYQfHQabU",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiZ2Jwa1FQM1ltek1LT0pnQk96amthdGtEdk9SZlBrM1o0TWlyb0FtbFdFSSJ9",
        "attestationObject": "o2NmbXRmcGFja2VkaGF1dGhEYXRhWQFnSZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2NdAAAAAAAAAAAAAAAAAAAAAAAAAAAAID4GvVVqwO0QCoojxGmd1KMo0pJkRjBCBAIMmEHx0Gm1pAEDAzkBACBZAQDRhP4L1aQ6PaCKY7RVofceowNebsEskfiPGl9bEu4GHQ53G1b70Atvxi5clWWigLzAdd1o3DSPeY4cVfAd8sE8lIjRT-uVA1IlzNGDFe9xN27V8D7GkAUfPuhw5GlF1eiVGrjC3E3qApxwfayZcL7soVcrVMKQru7OsCcm9WEpQRWdVGp93RBvTrhgVZeDFnUnBgZ1e0oFFRAp3M5HcpqYYCYkyOKNqfIcz8QRZlSYul-oeLT4R47KdcSstQHpQklYc5744CvMPiWOuPDWY37IrpEoDyuyxEtg4mHXOC3WcLDf0gvfVl98-NSMGcMl6974FHtN8vtBUXjm2zoatORPIUMBAAFnYXR0U3RtdKJjYWxnOQEAY3NpZ1kBAFT4Gq20RiPBancYgbnzSd5nfJDex1Ru8F9vLXt4Eh-gmccDSXdhNJNp-ApKw2g83khy0K2DIWYWULo9wb4xArbX6LVBl7gOlyo183AOa7VSNt_fm50hY3BlxPvz9N1c6uYGG7B0mm_Lxs6rz1Ax3XcMuRtwaP-mVYg_Wh8sjPZKyFXfrjzSMUMYP_ODWG_cRAYB8rhJoCwDFDDexvdL232Y1ruUMhNSYODFlL1fHSdwCH-AAlJq9U1kDysF1LvMldxKQvRBb1rwwISl7cL_2Rxd5IEs2SoNAKsr9MJQl-BS6fnd2N9_R2qP149aa37QuN-P-J4ID-jLe7qmvOz7FwQ",
        "transports": [
          "internal"
        ]
      }
    },
    "assertion": {
      "id": "Pga9VWrA7RAKiiPEaZ3UoyjSkmRGMEIEAgyYQfHQabU",
      "rawId": "Pga9VWrA7RAKiiPEaZ3UoyjSkmRGMEIEAgyYQfHQabU",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uZ2V0Iiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiZ2Jwa1FQM1ltek1LT0pnQk96amthdGtEdk9SZlBrM1o0TWlyb0FtbFdFSSJ9",
        "authenticatorData": "SZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2MdAAAAAQ",
        "signature": "Ag05yVmqDXRSXSlQ3DHdXA_NwyyXwEfER-KCQC2n5l7Ws5xtrQUbjTw2Oyt5293XkGam2_eYvoIj_6aHbWEPx5VK8wFSHErnsj6y8Zcc1yL8Eb9F0FkzdHnv1aQ2CV2cqQwfktKKExwbBStl8XTSxuYJpAc7S7JsCN5yrContujd7Sl8DhEXBWsjCGwWaMC6OSLmpPQH_T_ArfCFmNWrNJiURUzd-qrdoBrSjSRqthTA4ZXafJAkX6RDnVZsi2h40xl2--26ybrRNDgKFjqKEE3oUvHZmcM72oh-tXzFCBLonzCEP9tu23w1NsGdaItsQEe5QfD5490vkfZJNHojrw"
      }
    },
    "framed": {
      "id": "Pga9VWrA7RAKiiPEaZ3UoyjSkmRGMEIEAgyYQfHQabU",
      "rawId": "Pga9VWrA7RAKiiPEaZ3UoyjSkmRGMEIEAgyYQfHQabU",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uZ2V0Iiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiZ2Jwa1FQM1ltek1LT0pnQk96amthdGtEdk9SZlBrM1o0TWlyb0FtbFdFSSIsImNyb3NzT3JpZ2luIjp0cnVlLCJ0b3BPcmlnaW4iOiJodHRwczovL2V4YW1wbGUub3JnIn0",
        "authenticatorData": "SZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2MdAAAAAg",
        "signature": "P6Ra-TegY5Fqi824sCWJGTaK_8y5wfVl1iHvN8CQPvji56DeE6MHfnfl7BmU0QLEU33mtbRFTQk5agEuFf5iOeT_b-a-3S74l16lSraz4tu4w6iG4WFtSxe5Twe9IyTzK-hfnQh5Icj3p5anFYZkNqNRy8mHMyoADsQLzhBjDf1gtYb6lCZm34JhEz_8eTbHKoJI6IDLOMJeCQQooCWtsFFe2YLmBAWe80v2SlQmXhO47_nXklEKZNIN6trzsg2w15ZhdsUJ1tqrMjXMbQhtvHjEEAwJG9zwQfZF51TnOirNElQOrl6su23oN4OYGa77qiQKGm_lYSJvSDAGsuGTyQ"
      }
    },
    "other": {
      "id": "Pga9VWrA7RAKiiPEaZ3UoyjSkmRGMEIEAgyYQfHQabU",
      "rawId": "Pga9VWrA7RAKiiPEaZ3UoyjSkmRGMEIEAgyYQfHQabU",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiZ2Jwa1FQM1ltek1LT0pnQk96amthdGtEdk9SZlBrM1o0TWlyb0FtbFdFSSJ9",
        "attestationObject": "o2NmbXRrdW5zdXBwb3J0ZWRoYXV0aERhdGFZAWdJlg3liA6MaHQ0Fw9kdmBbj-SuuaKGMseZXPO6gx2XY10AAAAAAAAAAAAAAAAAAAAAAAAAAAAgPga9VWrA7RAKiiPEaZ3UoyjSkmRGMEIEAgyYQfHQabWkAQMDOQEAIFkBANGE_gvVpDo9oIpjtFWh9x6jA15uwSyR-I8aX1sS7gYdDncbVvvQC2_GLlyVZaKAvMB13WjcNI95jhxV8B3ywTyUiNFP65UDUiXM0YMV73E3btXwPsaQBR8-6HDkaUXV6JUauMLcTeoCnHB9rJlwvuyhVytUwpCu7s6wJyb1YSlBFZ1Uan3dEG9OuGBVl4MWdScGBnV7SgUVECnczkdymphgJiTI4o2p8hzPxBFmVJi6X6h4tPhHjsp1xKy1AelCSVhznvjgK8w-JY648NZjfsiukSgPK7LES2DiYdc4LdZwsN_SC99WX3z41IwZwyXr3vgUe03y-0FReObbOhq05E8hQwEAAWdhdHRTdG10oA",
        "transports": [
          "internal"
        ]
      }
    }
  }
])json";
