// Domain: glab-membership
// Node 版で作った値。Node 版は消したので、直すときはここを直す。
#pragma once
#include <string_view>
// 1 つの文字列リテラルの長さの上限を避けて分ける。
inline constexpr std::string_view glab_samples =
    R"node({
 "now": "2027-01-15T08:00:00.000Z",
 "configs": [
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": {
     "org": "glab-org",
     "appId": "123",
     "installationId": "456",
     "privateKeyPem": "-----BEGIN PRIVATE KEY-----\nAAAA\nBBBB\n-----END PRIVATE KEY-----",
     "webhookSecret": "wwwwwwwwwwwwwwww",
     "studentTeam": "students",
     "alumniTeam": "alumni"
    }
   }
  },
  {
   "env": {},
   "value": null
  },
  {
   "env": {
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": null
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": " 22222222-2222-4222-8222-22222222222A ",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-22222222222A",
    "github": {
     "org": "glab-org",
     "appId": "123",
     "installationId": "456",
     "privateKeyPem": "-----BEGIN PRIVATE KEY-----\nAAAA\nBBBB\n-----END PRIVATE KEY-----",
     "webhookSecret": "wwwwwwwwwwwwwwww",
     "studentTeam": "students",
     "alumniTeam": "alumni"
    }
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "glab",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": null
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "-x",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "a/b",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "12a",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_O)node"
    R"node(RG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "x",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww",
    "CERNERE_GLAB_GITHUB_STUDENT_TEAM": " in-school ",
    "CERNERE_GLAB_GITHUB_ALUMNI_TEAM": "ob"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": {
     "org": "glab-org",
     "appId": "123",
     "installationId": "456",
     "privateKeyPem": "-----BEGIN PRIVATE KEY-----\nAAAA\nBBBB\n-----END PRIVATE KEY-----",
     "webhookSecret": "wwwwwwwwwwwwwwww",
     "studentTeam": "in-school",
     "alumniTeam": "ob"
    }
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww",
    "CERNERE_GLAB_GITHUB_STUDENT_TEAM": "alumni"
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  },
  {
   "env": {
    "CERNERE_GLAB_ORGANIZATION_ID": "22222222-2222-4222-8222-222222222222",
    "CERNERE_GLAB_GITHUB_ORG": "glab-org",
    "CERNERE_GLAB_GITHUB_APP_ID": "123",
    "CERNERE_GLAB_GITHUB_INSTALLATION_ID": "456",
    "CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY": "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n",
    "CERNERE_GLAB_GITHUB_WEBHOOK_SECRET": "wwwwwwwwwwwwwwww",
    "CERNERE_GLAB_GITHUB_ALUMNI_TEAM": ""
   },
   "value": {
    "organizationId": "22222222-2222-4222-8222-222222222222",
    "github": null
   }
  }
 ],
 "transitions": [
  {
   "current": null,
   "action": "join",
   "value": {
    "ok": true,
    "next": {
     "status": "student",
     "joinedAt": "2027-01-15T08:00:00.000Z",
     "alumniAt": null
    }
   }
  },
  {
   "current": null,
   "action": "graduate",
   "value": {
    "ok": false,
    "reason": "Record the GLab join first"
   }
  },
  {
   "current": null,
   "action": "restore_student",
   "value": {
    "ok": false,
    "reason": "Only an alumnus can be restored"
   }
  },
  {
   "current": {
    "status": "student",
    "joinedAt": "2026-04-01T00:00:00.000Z",
    "alumniAt": null
   },
   "action": "join",
   "value": {
    "ok": false,
    "reason": "Already recorded as a GLab member"
   }
  },
  {
   "current": {
    "status": "student",
    "joinedAt": "2026-04-01T00:00:00.000Z",
    "alumniAt": null
   },
   "action": "graduate",
   "value": {
    "ok": true,
    "next": {
     "status": "alumni",
     "joinedAt": "2026-04-01T00:00:00.000Z",
     "alumniAt": "2027-01-15T08:00:00.000Z"
    }
   }
  },
  {
   "current": {
    "status": "student",
    "joinedAt": "2026-04-01T00:00:00.000Z",
    "alumniAt": null
   },
   "action": "restore_student",
   "value": {
    "ok": false,
    "reason": "Only an alumnus can be restored"
   }
  },
  {
   "current": {
    "status": "alumni",
    "joinedAt": "2026-04-01T00:00:00.000Z",
    "alumniAt": "2026-10-01T00:00:00.000Z"
   },
   "action": "join",
   "value": {
    "ok": false,
    "reason": "Already recorded as a GLab member"
   }
  },
  {
   "current": {
    "status": "alumni",
    "joinedAt": "2026-04-01T00:00:00.000Z",
    "alumniAt": "2026-10-01T00:00:00.000Z"
   },
   "action": "graduate",
   "value": {
    "ok": false,
    "reason": "Already an alumnus"
   }
  },
  {
   "current": {
    "status": "alumni",
    "joinedAt": "2026-04-01T00:00:00.000Z",
    "alumniAt": "2026-10-01T00:00:00.000Z"
   },
   "action": "restore_student",
   "value": {
    "ok": true,
    "next": {
     "status": "student",
     "joinedAt": "2026-04-01T00:00:00.000Z",
     "alumniAt": null
    }
   }
  }
 ],
 "reconciles": [
  {
   "records": [],
   "students": [],
   "alumni": [],
   "value": []
  },
  {
   "records": [],
   "students": [
    "Stranger",
    "stranger",
    "x"
   ],
   "alumni": [
    "x",
    "Y"
   ],
   "value": [
    {
     "kind": "unknown_member",
     "userId": null,
     "displayName": null,
     "githubLogin": "Stranger"
    },
    {
     "kind": "unknown_member",
     "userId": null,
     "displayName": null,
     "githubLogin": "stranger"
    },
    {
     "kind": "unknown_member",
     "userId": null,
     "displayName": null,
     "githubLogin": "x"
    },
    {
     "kind": "unknown_member",
     "userId": null,
     "displayName": null,
     "githubLogin": "Y"
    }
   ]
  },
  {
   "records": [
    {
     "userId": "s1",
     "displayName": "名前 s1",
     "status": "student",
     "githubLogin": "OkStudent"
    },
    {
     "userId": "s2",
     "displayName": "名前 s2",
     "status": "student",
     "githubLogin": "missing"
    },
    {
     "userId": "s3",
     "displayName": "名前 s3",
     "status": "student",
     "githubLogin": "both"
    },
    {
     "userId": "a1",
     "displayName": "名前 a1",
     "status": "alumni",
     "githubLogin": "lingering"
    },
    {
     "userId": "a2",
     "displayName": "名前 a2",
     "status": "alumni",
     "githubLogin": "OK-ob"
    },
    {
     "userId": "a3",
     "displayName": "名前 a3",
     "status": "alumni",
     "githubLogin": "Both"
    },
    {
     "userId": "u1",
     "displayName": "名前 u1",
     "status": "student",
     "githubLogin": null
    }
   ],
   "students": [
    "okstudent",
    "LINGERING",
    "both",
    "stranger"
   ],
   "alumni": [
    "ok-ob",
    "BOTH"
   ],
   "value": [
    {
     "kind": "student_missing",
     "userId": "s2",
     "displayName": "名前 s2",
     "githubLogin": "missing"
    },
    {
     "kind": "student_in_alumni_team",
     "userId": "s3",
     "displayName": "名前 s3",
     "githubLogin": "both"
    },
    {
     "kind": "alumni_in_student_team",
     "userId": "a1",
     "displayName": "名前 a1",
     "githubLogin": "lingering"
    },
    {
     "kind": "alumni_missing",
     "userId": "a1",
     "displayName": "名前 a1",
     "githubLogin": "lingering"
    },
    {
     "kind": "alumni_in_student_team",
     "userId": "a3",
     "displayName": "名前 a3",
     "githubLogin": "Both"
    },
    {
     "kind": "unlinked",
     "userId": "u1",
     "displayName": "名前 u1",
     "githubLogin": null
    },
    {
     "kind": "unknown_member",
     "userId": null,
     "displayName": null,
     "githubLogin": "stranger"
    }
   ]
  }
 ],
 "operations": [
  {
   "name": "login",
   "replies": [
    [
     200,
     {
      "login": "Seven"
     }
    ]
   ],
   "sent": [
    {
     "method": "GET",
     "path": "/user/7",
     "body": null
    }
   ],
   "value": "Seven"
  },
  {
   "name": "login なし",
   "replies": [
    [
     404,
     {}
    ]
   ],
   "sent": [
    {
     "method": "GET",
     "path": "/user/7",
     "body": null
    }
   ],
   "value": null
  },
  {
   "name": "login の失敗",
   "replies": [
    [
     500,
     {}
    ]
   ],
   "sent": [
    {
     "method": "GET",
     "path": "/user/7",
     "body": null
    }
   ],
   "error": "GitHub user lookup failed (500)"
  },
  {
   "name": "login が文字列でない",
   "replies": [
    [
     200,
     {
      "login": 5
     }
    ]
   ],
   "sent": [
    {
     "method": "GET",
     "path": "/user/7",
     "body": null
    }
   ],
   "value": null
  },
  {
   "name": "追加",
   "replies": [
    [
     200,
     {}
    ]
   ],
   "sent": [
  )node"
    R"node(  {
     "method": "PUT",
     "path": "/orgs/glab%20org/teams/students/memberships/a%20b",
     "body": {
      "role": "member"
     }
    }
   ],
   "value": null
  },
  {
   "name": "追加の失敗",
   "replies": [
    [
     403,
     {}
    ]
   ],
   "sent": [
    {
     "method": "PUT",
     "path": "/orgs/glab%20org/teams/students/memberships/a",
     "body": {
      "role": "member"
     }
    }
   ],
   "error": "GitHub team add failed (403)"
  },
  {
   "name": "除外",
   "replies": [
    [
     204,
     null
    ]
   ],
   "sent": [
    {
     "method": "DELETE",
     "path": "/orgs/glab%20org/teams/alumni%2Fob/memberships/a",
     "body": null
    }
   ],
   "value": null
  },
  {
   "name": "居ない人の除外",
   "replies": [
    [
     404,
     {}
    ]
   ],
   "sent": [
    {
     "method": "DELETE",
     "path": "/orgs/glab%20org/teams/students/memberships/a",
     "body": null
    }
   ],
   "value": null
  },
  {
   "name": "除外の失敗",
   "replies": [
    [
     500,
     {}
    ]
   ],
   "sent": [
    {
     "method": "DELETE",
     "path": "/orgs/glab%20org/teams/students/memberships/a",
     "body": null
    }
   ],
   "error": "GitHub team remove failed (500)"
  },
  {
   "name": "一員",
   "replies": [
    [
     200,
     [
      {
       "login": "user0"
      },
      {
       "login": "user1"
      },
      {
       "login": "user2"
      },
      {
       "login": "user3"
      },
      {
       "login": "user4"
      },
      {
       "login": "user5"
      },
      {
       "login": "user6"
      },
      {
       "login": "user7"
      },
      {
       "login": "user8"
      },
      {
       "login": "user9"
      },
      {
       "login": "user10"
      },
      {
       "login": "user11"
      },
      {
       "login": "user12"
      },
      {
       "login": "user13"
      },
      {
       "login": "user14"
      },
      {
       "login": "user15"
      },
      {
       "login": "user16"
      },
      {
       "login": "user17"
      },
      {
       "login": "user18"
      },
      {
       "login": "user19"
      },
      {
       "login": "user20"
      },
      {
       "login": "user21"
      },
      {
       "login": "user22"
      },
      {
       "login": "user23"
      },
      {
       "login": "user24"
      },
      {
       "login": "user25"
      },
      {
       "login": "user26"
      },
      {
       "login": "user27"
      },
      {
       "login": "user28"
      },
      {
       "login": "user29"
      },
      {
       "login": "user30"
      },
      {
       "login": "user31"
      },
      {
       "login": "user32"
      },
      {
       "login": "user33"
      },
      {
       "login": "user34"
      },
      {
       "login": "user35"
      },
      {
       "login": "user36"
      },
      {
       "login": "user37"
      },
      {
       "login": "user38"
      },
      {
       "login": "user39"
      },
      {
       "login": "user40"
      },
      {
       "login": "user41"
      },
      {
       "login": "user42"
      },
      {
       "login": "user43"
      },
      {
       "login": "user44"
      },
      {
       "login": "user45"
      },
      {
       "login": "user46"
      },
      {
       "login": "user47"
      },
      {
       "login": "user48"
      },
      {
       "login": "user49"
      },
      {
       "login": "user50"
      },
      {
       "login": "user51"
      },
      {
       "login": "user52"
      },
      {
       "login": "user53"
      },
      {
       "login": "user54"
      },
      {
       "login": "user55"
      },
      {
       "login": "user56"
      },
      {
       "login": "user57"
      },
      {
       "login": "user58"
      },
      {
       "login": "user59"
      },
      {
       "login": "user60"
      },
      {
       "login": "user61"
      },
      {
       "login": "user62"
      },
      {
       "login": "user63"
      },
      {
       "login": "user64"
      },
      {
       "login": "user65"
      },
      {
       "login": "user66"
      },
      {
       "login": "user67"
      },
      {
       "login": "user68"
      },
      {
       "login": "user69"
      },
      {
       "login": "user70"
      },
      {
       "login": "user71"
      },
      {
       "login": "user72"
      },
      {
       "login": "user73"
      },
      {
       "login": "user74"
      },
      {
       "login": "user75"
      },
      {
       "login": "user76"
      },
      {
       "login": "user77"
      },
      {
       "login": "user78"
      },
      {
       "login": "user79"
      },
      {
       "login": "user80"
      },
      {
       "login": "user81"
      },
      {
       "login": "user82"
      },
      {
       "login": "user83"
      },
      {
       "login": "user84"
      },
      {
       "login": "user85"
      },
      {
       "login": "user86"
      },
      {
       "login": "user87"
      },
      {
       "login": "user88"
      },
      {
       "login": "user89"
      },
      {
       "login": "user90"
      },
      {
       "login": "user91"
      },
      {
       "login": "user92"
      },
      {
       "login": "user93"
      },
      {
       "login": "user94"
      },
      {
       "login": "user95"
      },
      {
       "login": "user96"
      },
      {
       "login": "user97"
      },
      {
       "login": "user98"
      },
      {
       "login": "user99"
      }
     ]
    ],
    [
     200,
     [
      {
       "login": "user100"
      },
      {
       "login": "user101"
      },
      {
       "login": null
      },
      {
       "login": "user1"
      }
     ]
    ],
    [
     200,
     [
      {
       "login": "invited"
      },
      {
       "login": "user2"
      }
     ]
    ]
   ],
   "sent": [
    {
     "method": "GET",
     "path": "/orgs/glab%20org/teams/students/members?per_page=100&page=1",
     "body": null
    },
    {
     "method": "GET",
     "path": "/orgs/glab%20org/teams/students/members?per_page=100&page=2",
     "body": null
    },
    {
     "method": "GET",
     "path": "/orgs/glab%20org/teams/students/invitations?per_page=100",
     "body": null
    }
   ],
   "value": [
    "user0",
    "user1",
    "user2",
    "user3",
    "user4",
    "user5",
    "user6",
    "user7",
    "user8",
    "user9",
    "user10",
    "user11",
    "user12",
    "user13",
    "user14",
    "user15",
    "user16",
    "user17",
    "user18",
    "user19",
    "user20",
    "user21",
    "user22",
    "user23",
    "user24",
    "user25",
    "user26",
    "user27",
    "user28",
    "user29",
    "user30",
    "user31",
    "user32",
    "user33",
    "user34",
    "user35",
    "user36",
    "user37",
    "user38",
    "user39",
    "user40",
    "user41",
    "user42",
    "user43",
    "user44",
    "user45",
    "user46",
    "user47",
    "user48",
    "user49",
    "user50",
    "user51",
    "user52",
    "user53",
    "user54",
    "user55",
    "user56",
    "user57",
    "user58",
    "user59",
    "user60",
    "user61",
    "user62",
    "user63",
    "user64",
    "user65",
    "user66",
    "user67",
    "user68",
    "user69",
    "user70",
    "user71",
    "user72",
    "user73",
    "user74",
    "user75",
    "user76",
    "user77",
    "user78",
    "user79",
    "user80",
    "user81",
    "user82",
    "user83",
    "user84",
    "user85",
    "user86",
    "user87",
    "user88",
    "user89",
    "user90",
    "user91",
    "user92",
    "user93",
    "user94",
    "user95",
    "user96",
    "user97",
    "user98",
    "user99",
    "user100",
    "user101",
    "invited"
   ]
  },
  {
   "name": "ちょうど 100 人",
   "replies": [
    [
     200,
     [
      {
       "login": "user0"
      },
      {
       "login": "user1"
      },
      {
       "login": "user2"
      },
      {
       "login": "user3"
      },
      {
       "login": "user4"
      },
      {
       "login": "user5"
      },
      {
       "login": "user6"
      },
      )node"
    R"node({
       "login": "user7"
      },
      {
       "login": "user8"
      },
      {
       "login": "user9"
      },
      {
       "login": "user10"
      },
      {
       "login": "user11"
      },
      {
       "login": "user12"
      },
      {
       "login": "user13"
      },
      {
       "login": "user14"
      },
      {
       "login": "user15"
      },
      {
       "login": "user16"
      },
      {
       "login": "user17"
      },
      {
       "login": "user18"
      },
      {
       "login": "user19"
      },
      {
       "login": "user20"
      },
      {
       "login": "user21"
      },
      {
       "login": "user22"
      },
      {
       "login": "user23"
      },
      {
       "login": "user24"
      },
      {
       "login": "user25"
      },
      {
       "login": "user26"
      },
      {
       "login": "user27"
      },
      {
       "login": "user28"
      },
      {
       "login": "user29"
      },
      {
       "login": "user30"
      },
      {
       "login": "user31"
      },
      {
       "login": "user32"
      },
      {
       "login": "user33"
      },
      {
       "login": "user34"
      },
      {
       "login": "user35"
      },
      {
       "login": "user36"
      },
      {
       "login": "user37"
      },
      {
       "login": "user38"
      },
      {
       "login": "user39"
      },
      {
       "login": "user40"
      },
      {
       "login": "user41"
      },
      {
       "login": "user42"
      },
      {
       "login": "user43"
      },
      {
       "login": "user44"
      },
      {
       "login": "user45"
      },
      {
       "login": "user46"
      },
      {
       "login": "user47"
      },
      {
       "login": "user48"
      },
      {
       "login": "user49"
      },
      {
       "login": "user50"
      },
      {
       "login": "user51"
      },
      {
       "login": "user52"
      },
      {
       "login": "user53"
      },
      {
       "login": "user54"
      },
      {
       "login": "user55"
      },
      {
       "login": "user56"
      },
      {
       "login": "user57"
      },
      {
       "login": "user58"
      },
      {
       "login": "user59"
      },
      {
       "login": "user60"
      },
      {
       "login": "user61"
      },
      {
       "login": "user62"
      },
      {
       "login": "user63"
      },
      {
       "login": "user64"
      },
      {
       "login": "user65"
      },
      {
       "login": "user66"
      },
      {
       "login": "user67"
      },
      {
       "login": "user68"
      },
      {
       "login": "user69"
      },
      {
       "login": "user70"
      },
      {
       "login": "user71"
      },
      {
       "login": "user72"
      },
      {
       "login": "user73"
      },
      {
       "login": "user74"
      },
      {
       "login": "user75"
      },
      {
       "login": "user76"
      },
      {
       "login": "user77"
      },
      {
       "login": "user78"
      },
      {
       "login": "user79"
      },
      {
       "login": "user80"
      },
      {
       "login": "user81"
      },
      {
       "login": "user82"
      },
      {
       "login": "user83"
      },
      {
       "login": "user84"
      },
      {
       "login": "user85"
      },
      {
       "login": "user86"
      },
      {
       "login": "user87"
      },
      {
       "login": "user88"
      },
      {
       "login": "user89"
      },
      {
       "login": "user90"
      },
      {
       "login": "user91"
      },
      {
       "login": "user92"
      },
      {
       "login": "user93"
      },
      {
       "login": "user94"
      },
      {
       "login": "user95"
      },
      {
       "login": "user96"
      },
      {
       "login": "user97"
      },
      {
       "login": "user98"
      },
      {
       "login": "user99"
      }
     ]
    ],
    [
     200,
     []
    ],
    [
     200,
     []
    ]
   ],
   "sent": [
    {
     "method": "GET",
     "path": "/orgs/glab%20org/teams/students/members?per_page=100&page=1",
     "body": null
    },
    {
     "method": "GET",
     "path": "/orgs/glab%20org/teams/students/members?per_page=100&page=2",
     "body": null
    },
    {
     "method": "GET",
     "path": "/orgs/glab%20org/teams/students/invitations?per_page=100",
     "body": null
    }
   ],
   "value": [
    "user0",
    "user1",
    "user2",
    "user3",
    "user4",
    "user5",
    "user6",
    "user7",
    "user8",
    "user9",
    "user10",
    "user11",
    "user12",
    "user13",
    "user14",
    "user15",
    "user16",
    "user17",
    "user18",
    "user19",
    "user20",
    "user21",
    "user22",
    "user23",
    "user24",
    "user25",
    "user26",
    "user27",
    "user28",
    "user29",
    "user30",
    "user31",
    "user32",
    "user33",
    "user34",
    "user35",
    "user36",
    "user37",
    "user38",
    "user39",
    "user40",
    "user41",
    "user42",
    "user43",
    "user44",
    "user45",
    "user46",
    "user47",
    "user48",
    "user49",
    "user50",
    "user51",
    "user52",
    "user53",
    "user54",
    "user55",
    "user56",
    "user57",
    "user58",
    "user59",
    "user60",
    "user61",
    "user62",
    "user63",
    "user64",
    "user65",
    "user66",
    "user67",
    "user68",
    "user69",
    "user70",
    "user71",
    "user72",
    "user73",
    "user74",
    "user75",
    "user76",
    "user77",
    "user78",
    "user79",
    "user80",
    "user81",
    "user82",
    "user83",
    "user84",
    "user85",
    "user86",
    "user87",
    "user88",
    "user89",
    "user90",
    "user91",
    "user92",
    "user93",
    "user94",
    "user95",
    "user96",
    "user97",
    "user98",
    "user99"
   ]
  },
  {
   "name": "招待が見えない",
   "replies": [
    [
     200,
     [
      {
       "login": "user0"
      }
     ]
    ],
    [
     403,
     {}
    ]
   ],
   "sent": [
    {
     "method": "GET",
     "path": "/orgs/glab%20org/teams/students/members?per_page=100&page=1",
     "body": null
    },
    {
     "method": "GET",
     "path": "/orgs/glab%20org/teams/students/invitations?per_page=100",
     "body": null
    }
   ],
   "value": [
    "user0"
   ]
  },
  {
   "name": "一員の失敗",
   "replies": [
    [
     404,
     {}
    ]
   ],
   "sent": [
    {
     "method": "GET",
     "path": "/orgs/glab%20org/teams/students/members?per_page=100&page=1",
     "body": null
    }
   ],
   "error": "GitHub team members failed (404)"
  },
  {
   "name": "権限",
   "replies": [
    [
     204,
     null
    ]
   ],
   "sent": [
    {
     "method": "PUT",
     "path": "/orgs/glab%20org/teams/students/repos/glab-org/new%20app",
     "body": {
      "permission": "push"
     }
    }
   ],
   "value": null
  },
  {
   "name": "権限の失敗",
   "replies": [
    [
     422,
     {}
    ]
   ],
   "sent": [
    {
     "method": "PUT",
     "path": "/orgs/glab%20org/teams/students/repos/glab-org/app",
     "body": {
      "permission": "pull"
     }
    }
   ],
   "error": "GitHub team repo grant failed (422)"
  },
  {
   "name": "名前の形",
   "replies": [],
   "sent": [],
   "error": "Invalid repository name"
  },
  {
   "name": "組織の設定",
   "replies": [
    [
     200,
     {}
    ]
   ],
   "sent": [
    {
     "method": "PATCH",
     "path": "/orgs/glab%20org",
     "body": {
      "default_repository_permission": "none",
      "members_can_create_repositories": true,
      "members_can_create_private_repositories": true,
      "members_can_create_public_repositories": false,
      "members_can_create_internal_repositories": false
     }
    }
   ],
   "value": null
  },
  {
   "name": "組織の設定の失敗",
   "replies": [
    [
     403,
     {}
    ]
   ],
   "sent": [
    {
     "method": "PATCH",
     "path": "/orgs/glab%20org",
     "body": {
      "default_repository_permission": "none",
      "members_can_create_repositories": true,
      "members_can_create_private_repositories": true,
      "memb)node"
    R"node(ers_can_create_public_repositories": false,
      "members_can_create_internal_repositories": false
     }
    }
   ],
   "error": "GitHub org settings failed (403)"
  }
 ],
 "secret": "wwwwwwwwwwwwwwww",
 "body": "{\"action\":\"created\",\"x\":\"日本語\"}",
 "signatures": [
  {
   "header": "sha256=bcbe0b5d245df82af4373d3b7d8629af1e1220248e79379af1ce6882243613c4",
   "value": true
  },
  {
   "header": "SHA256=BCBE0B5D245DF82AF4373D3B7D8629AF1E1220248E79379AF1CE6882243613C4",
   "value": false
  },
  {
   "header": "bcbe0b5d245df82af4373d3b7d8629af1e1220248e79379af1ce6882243613c4",
   "value": false
  },
  {
   "header": "",
   "value": false
  },
  {
   "header": "sha256=0000000000000000000000000000000000000000000000000000000000000000",
   "value": false
  },
  {
   "header": "sha1=bcbe0b5d245df82af4373d3b7d8629af1e1220248e79379af1ce6882243613c4",
   "value": false
  },
  {
   "header": "sha256=bcbe0b5d245df82af4373d3b7d8629af1e1220248e79379af1ce6882243613c40",
   "value": false
  }
 ],
 "webhooks": [
  {
   "event": "ping",
   "payload": {},
   "status": null,
   "value": {
    "handled": false,
    "reason": "ping"
   },
   "recorded": null,
   "grants": []
  },
  {
   "event": "push",
   "payload": {
    "action": "created",
    "repository": {
     "full_name": "glab-org/app",
     "owner": {
      "login": "GLAB-org"
     }
    },
    "sender": {
     "id": 7
    }
   },
   "status": null,
   "value": {
    "handled": false,
    "reason": "ignored_event"
   },
   "recorded": null,
   "grants": []
  },
  {
   "event": "repository",
   "payload": null,
   "status": null,
   "value": {
    "handled": false,
    "reason": "ignored_action"
   },
   "recorded": null,
   "grants": []
  },
  {
   "event": "repository",
   "payload": {
    "action": "deleted",
    "repository": {
     "full_name": "glab-org/app",
     "owner": {
      "login": "GLAB-org"
     }
    },
    "sender": {
     "id": 7
    }
   },
   "status": null,
   "value": {
    "handled": false,
    "reason": "ignored_action"
   },
   "recorded": null,
   "grants": []
  },
  {
   "event": "repository",
   "payload": {
    "action": "created",
    "repository": {
     "full_name": "x/y",
     "owner": {
      "login": "x"
     }
    },
    "sender": {
     "id": 7
    }
   },
   "status": null,
   "value": {
    "handled": false,
    "reason": "other_owner"
   },
   "recorded": null,
   "grants": []
  },
  {
   "event": "repository",
   "payload": {
    "action": "created",
    "sender": {
     "id": 7
    }
   },
   "status": null,
   "value": {
    "handled": false,
    "reason": "other_owner"
   },
   "recorded": null,
   "grants": []
  },
  {
   "event": "repository",
   "payload": {
    "action": "created",
    "repository": {
     "full_name": "",
     "owner": {
      "login": "glab-org"
     }
    },
    "sender": {
     "id": 7
    }
   },
   "status": null,
   "value": {
    "handled": false,
    "reason": "other_owner"
   },
   "recorded": null,
   "grants": []
  },
  {
   "event": "repository",
   "payload": {
    "action": "created",
    "repository": {
     "full_name": "glab-org/app",
     "owner": {
      "login": "GLAB-org"
     }
    },
    "sender": {
     "id": 7
    }
   },
   "status": "student",
   "value": {
    "handled": true,
    "granted": 2
   },
   "recorded": {
    "repoFullName": "glab-org/app",
    "creatorGithubId": 7,
    "creatorUserId": "u7",
    "creatorStatus": "student",
    "grantedAt": true
   },
   "grants": [
    {
     "team": "students",
     "repo": "glab-org/app",
     "permission": "push"
    },
    {
     "team": "alumni/ob",
     "repo": "glab-org/app",
     "permission": "pull"
    }
   ]
  },
  {
   "event": "repository",
   "payload": {
    "action": "created",
    "repository": {
     "full_name": "glab-org/app",
     "owner": {
      "login": "GLAB-org"
     }
    },
    "sender": {
     "id": 7
    }
   },
   "status": "alumni",
   "value": {
    "handled": true,
    "granted": 0
   },
   "recorded": {
    "repoFullName": "glab-org/app",
    "creatorGithubId": 7,
    "creatorUserId": "u7",
    "creatorStatus": "alumni",
    "grantedAt": false
   },
   "grants": []
  },
  {
   "event": "repository",
   "payload": {
    "action": "created",
    "repository": {
     "full_name": "glab-org/app",
     "owner": {
      "login": "GLAB-org"
     }
    },
    "sender": {
     "id": 7
    }
   },
   "status": null,
   "value": {
    "handled": true,
    "granted": 0
   },
   "recorded": {
    "repoFullName": "glab-org/app",
    "creatorGithubId": 7,
    "creatorUserId": null,
    "creatorStatus": null,
    "grantedAt": false
   },
   "grants": []
  },
  {
   "event": "repository",
   "payload": {
    "action": "created",
    "repository": {
     "full_name": "glab-org/app",
     "owner": {
      "login": "GLAB-org"
     }
    },
    "sender": {
     "id": "7"
    }
   },
   "status": "student",
   "value": {
    "handled": true,
    "granted": 0
   },
   "recorded": {
    "repoFullName": "glab-org/app",
    "creatorGithubId": null,
    "creatorUserId": null,
    "creatorStatus": null,
    "grantedAt": false
   },
   "grants": []
  },
  {
   "event": "repository",
   "payload": {
    "action": "created",
    "repository": {
     "full_name": "glab-org/app",
     "owner": {
      "login": "GLAB-org"
     }
    }
   },
   "status": "student",
   "value": {
    "handled": true,
    "granted": 0
   },
   "recorded": {
    "repoFullName": "glab-org/app",
    "creatorGithubId": null,
    "creatorUserId": null,
    "creatorStatus": null,
    "grantedAt": false
   },
   "grants": []
  }
 ],
 "jwt": "eyJhbGciOiJSUzI1NiIsInR5cCI6IkpXVCJ9.eyJpYXQiOjk0MCwiZXhwIjoxNTQwLCJpc3MiOiIxMjMifQ"
})node";
