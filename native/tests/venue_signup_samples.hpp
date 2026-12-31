// Domain: authentication
#pragma once
// Node 版で作った値。Node 版は消したので、直すときはここを直す (公開データだけ)。
inline constexpr char venue_signup_samples[] = R"json([
  {
    "challenge": "P2_UdDhVBHWOLLEPwTUa8ogRVNIbipyUo-opFGH1HCE",
    "response": {
      "id": "1ygrdYieUgzPvDMGRdOqqai9ujJbj62XD9AGc8VB1y0",
      "rawId": "1ygrdYieUgzPvDMGRdOqqai9ujJbj62XD9AGc8VB1y0",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiUDJfVWREaFZCSFdPTExFUHdUVWE4b2dSVk5JYmlweVVvLW9wRkdIMUhDRSJ9",
        "attestationObject": "o2NmbXRkbm9uZWhhdXRoRGF0YVikSZYN5YgOjGh0NBcPZHZgW4_krrmihjLHmVzzuoMdl2NdAAAAAAAAAAAAAAAAAAAAAAAAAAAAINcoK3WInlIMz7wzBkXTqqmovboyW4-tlw_QBnPFQdctpQECAyYgASFYILi2M9thIPxPlhmLIrVxgE4qSV6zDNfWNLqqybaLhGqEIlggtcHQefrGE46hfEaIQ5nYKQ1mKAzBc_A8XCACXygm-0lnYXR0U3RtdKA",
        "transports": [
          "internal"
        ]
      }
    }
  },
  {
    "challenge": "HoJZJn8EcKn_5baFuo7raY3mBqTsXsTb6rUG_YVAlrk",
    "response": {
      "id": "KJ12-loI_l6qK8pK3Q-zVYCA3l57Z8DchXMdmoISIo4",
      "rawId": "KJ12-loI_l6qK8pK3Q-zVYCA3l57Z8DchXMdmoISIo4",
      "type": "public-key",
      "clientExtensionResults": {},
      "response": {
        "clientDataJSON": "eyJ0eXBlIjoid2ViYXV0aG4uY3JlYXRlIiwib3JpZ2luIjoiaHR0cDovL2xvY2FsaG9zdDo1MTczIiwiY2hhbGxlbmdlIjoiSG9KWkpuOEVjS25fNWJhRnVvN3JhWTNtQnFUc1hzVGI2clVHX1lWQWxyayJ9",
        "attestationObject": "o2NmbXRmcGFja2VkaGF1dGhEYXRhWKRJlg3liA6MaHQ0Fw9kdmBbj-SuuaKGMseZXPO6gx2XY10AAAAAAAAAAAAAAAAAAAAAAAAAAAAgKJ12-loI_l6qK8pK3Q-zVYCA3l57Z8DchXMdmoISIo6lAQIDJiABIVggq0mElg2PDBml35vCHFC0NNJhvLogQvOSEXhpGvsNJX8iWCAz38JoAZUpsQ69mRr84nkTEE4GAzFiiRgt-vWxAap4m2dhdHRTdG10omNhbGcmY3NpZ1hHMEUCIH8KOQHJT4_CNeZMpMDDr35IRH1UZs8WGpJv9tYERMD-AiEApR3ST9wuqbW3j_73XJfBqlgvBFy_5obKDP2rku9u1TU",
        "transports": [
          "internal"
        ]
      }
    }
  }
])json";
