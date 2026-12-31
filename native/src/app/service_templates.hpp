// Domain: project-definition
// Node 版で作った値。Node 版は消したので、直すときはここを直す。
#pragma once
namespace cr::app {
inline constexpr auto service_templates = R"node({
  "_template": {
    "project": {
      "key": "my_service",
      "name": "My Service",
      "description": ""
    },
    "endpoint": {
      "url": "http://localhost:3000",
      "frontend_url": "http://localhost:5173",
      "same_server": false,
      "bridge_path": "/my_service"
    },
    "data_sharing": [],
    "user_data": {
      "columns": {
        "example_field": {
          "type": "text",
          "module": "core",
          "nullable": true,
          "description": "Example user data field"
        }
      }
    }
  },
  "bibliotheca": {
    "project": {
      "key": "bibliotheca",
      "name": "Bibliotheca",
      "description": "本 / 機材 貸出台帳 (ISBN / QR スキャン + admin 専用返却)"
    },
    "endpoint": {
      "url": "http://localhost:17501",
      "frontend_url": "http://localhost:17501",
      "same_server": true,
      "bridge_path": "/bibliotheca"
    },
    "data_sharing": [],
    "user_data": {
      "columns": {}
    }
  },
  "excubitor": {
    "project": {
      "key": "excubitor",
      "name": "Excubitor",
      "description": "LUDIARS service launcher and operations control plane"
    },
    "data_sharing": [],
    "user_data": {
      "columns": {}
    }
  },
  "glab": {
    "project": {
      "key": "glab",
      "name": "GLab",
      "description": "GLab operations hub"
    },
    "endpoint": {
      "url": "http://localhost:5187",
      "frontend_url": "https://glab.ai-run-do.com",
      "same_server": true,
      "bridge_path": "/glab"
    },
    "data_sharing": [
      {
        "project_key": "aedilis",
        "modules": [
          "profile"
        ],
        "access": "read"
      }
    ],
    "signup_fields": {
      "version": 3,
      "fields": [
        {
          "column": "member_type",
          "label": "在校生／OB",
          "required": true,
          "input": "tabs",
          "options": [
            {
              "value": "student",
              "label": "在校生"
            },
            {
              "value": "alumni",
              "label": "OB"
            }
          ]
        },
        {
          "column": "name",
          "label": "名前",
          "required": true,
          "input": "text",
          "max_length": 200
        },
        {
          "column": "nickname",
          "label": "ニックネーム",
          "required": false,
          "input": "text",
          "max_length": 200
        },
        {
          "column": "role_title",
          "label": "役職",
          "required": true,
          "input": "text",
          "max_length": 200
        },
        {
          "column": "department_name",
          "label": "学科",
          "required": true,
          "input": "text",
          "max_length": 200,
          "visible_when": {
            "column": "member_type",
            "value": "student"
          }
        },
        {
          "column": "grade",
          "label": "学年",
          "required": true,
          "input": "number",
          "visible_when": {
            "column": "member_type",
            "value": "student"
          },
          "minimum": 1
        },
        {
          "column": "company",
          "label": "会社",
          "required": false,
          "input": "text",
          "max_length": 200,
          "visible_when": {
            "column": "member_type",
            "value": "alumni"
          }
        }
      ]
    },
    "user_data": {
      "columns": {
        "name": {
          "type": "text",
          "module": "profile",
          "nullable": false,
          "description": "氏名"
        },
        "role_title": {
          "type": "text",
          "module": "profile",
          "nullable": false,
          "description": "役職"
        },
        "member_type": {
          "type": "text",
          "module": "profile",
          "nullable": true,
          "description": "在校生 student / OB alumni"
        },
        "nickname": {
          "type": "text",
          "module": "profile",
          "nullable": true,
          "description": "任意のニックネーム"
        },
        "company": {
          "type": "text",
          "module": "profile",
          "nullable": true,
          "description": "OBの会社（任意）"
        },
        "department_name": {
          "type": "text",
          "module": "profile",
          "nullable": true,
          "description": "所属学科（在校生は必須）"
        },
        "grade": {
          "type": "integer",
          "module": "profile",
          "nullable": true,
          "description": "学年"
        },
        "desired_job": {
          "type": "text",
          "module": "profile",
          "nullable": true,
          "description": "希望職種"
        },
        "available_now": {
          "type": "boolean",
          "module": "presence",
          "nullable": true,
          "description": "おれひま",
          "default_value": "false"
        },
        "available_until": {
          "type": "timestamp",
          "module": "presence",
          "nullable": true,
          "description": "おれひま有効期限"
        },
        "current_location": {
          "type": "text",
          "module": "presence",
          "nullable": true,
          "description": "本人申告の現在地"
        }
      }
    }
  },
  "imperativus": {
    "project": {
      "key": "imperativus",
      "name": "Imperativus",
      "description": "音声コマンドルーター + Voice Assistant プラットフォーム"
    },
    "endpoint": {
      "url": "http://localhost:5963",
      "frontend_url": "http://localhost:5963",
      "same_server": true,
      "bridge_path": "/imperativus"
    },
    "user_data": {
      "columns": {
        "stt_language": {
          "type": "text",
          "module": "stt",
          "nullable": true,
          "description": "STT 認識言語コード (ja / en / zh ...)"
        },
        "stt_model": {
          "type": "text",
          "module": "stt",
          "nullable": true,
          "description": "STT モデルサイズ (tiny / base / small / medium / large-v3)"
        },
        "stt_device": {
          "type": "text",
          "module": "stt",
          "nullable": true,
          "description": "STT 推論デバイス (auto / cpu / cuda)"
        },
        "voice_auto_listen": {
          "type": "boolean",
          "module": "voice",
          "nullable": true,
          "description": "起動時に自動で音声入力を開始するか"
        },
        "voice_show_transcript": {
          "type": "boolean",
          "module": "voice",
          "nullable": true,
          "description": "UI に文字起こしを表示するか"
        },
        "voice_silence_timeout_ms": {
          "type": "integer",
          "module": "voice",
          "nullable": true,
          "description": "発話区切り判定の沈黙時間 (ms)"
        },
        "ui_theme": {
          "type": "text",
          "module": "ui",
          "nullable": true,
          "description": "UI テーマ (system / light / dark)"
        },
        "claude_working_directory": {
          "type": "text",
          "module": "claude",
          "nullable": true,
          "description": "Claude Code の作業ディレクトリ既定値"
        },
        "claude_timeout_secs": {
          "type": "integer",
          "module": "claude",
          "nullable": true,
          "description": "Claude Code 実行のタイムアウト (秒)"
        },
        "enabled_plugins": {
          "type": "json",
          "module": "plugins",
          "nullable": true,
          "description": "有効化したプラグイン名の配列"
        },
        "disabled_plugins": {
          "type": "json",
          "module": "plugins",
          "nullable": true,
          "description": "無効化したプラグイン名の配列"
        },
        "custom_voice_templates": {
          "type": "json",
          "module": "templates",
          "nullable": true,
          "description": "ユーザー定義の音声テンプレート ({ name, body, intent } の配列)"
        },
        "alexa_user_id": {
          "type": "text",
          "module": "alexa",
          "nullable": true,
          "description": "Alexa ユーザー ID (Alexa Skill 連携時の紐付け)"
        }
      }
    }
  },
  "schedula": {
    "project": {
      "key": "schedula",
      "name": "Schedula",
      "description": "汎用スケジューリング & 予約プラットフォーム"
    },
    "endpoint": {
      "url": "http://localhost:3000",
      "frontend_url": "http://localhost:5173",
      "same_server": false,
      "bridge_path": "/schedula"
    },
    "data_sharing": [
      {
        "project_key": "discutere",
        "modules": [
          "machina"
        ],
        "access": "readwrite",
        "description": "MACHINA タスク自動生成の連携 (Discutere に移行済み)"
      }
    ],
    "user_data": {
      "columns": {
        "major": {
          "type": "text",
          "module": "core",
          "nullable": true,
          "description": "学科・専攻"
        },
        "calendar_access_id": {
          "type": "text",
          "module": "calendar",
          "nullable": true,
          "description": "Google Calendar 連携 ID"
        },
        "google_calendar_sync_enabled": {
          "type": "boolean",
          "module": "integrations",
          "nullable": true,
          "description": "Google Calendar 同期有効フラグ"
        },
        "notification_preference": {
          "type": "json",
          "module": "notification",
          "nullable": true,
          "description": "通知設定 (チャネル・イベント・静寂時間)"
        },
        "reminder_timezone": {
          "type": "text",
          "module": "reminder",
          "nullable": true,
          "description": "リマインダーのタイムゾーン"
        },
        "alexa_user_id": {
          "type": "text",
          "module": "reminder",
          "nullable": true,
          "description": "Alexa ユーザー ID (Alexa リマインダー拡張)"
        },
        "pm_default_project_id": {
          "type": "text",
          "module": "pm",
          "nullable": true,
          "description": "PM デフォルトプロジェクト ID"
        },
        "external_api_key_id": {
          "type": "text",
          "module": "external_api",
          "nullable": true,
          "description": "外部 API キー ID"
        },
        "voting_auto_reply_enabled": {
          "type": "boolean",
          "module": "voting",
          "nullable": true,
          "description": "日程調整の自動回答有効フラグ"
        },
        "smart_scheduler_preference": {
          "type": "json",
          "module": "smart_scheduler",
          "nullable": true,
          "description": "自動配置スケジューラの優先設定"
        },
        "myplan_active_plan_id": {
          "type": "text",
          "module": "myplan",
          "nullable": true,
          "description": "現在アクティブなマイプラン ID"
        },
        "facility_booking_default_room": {
          "type": "text",
          "module": "m1_facility_booking",
          "nullable": true,
          "description": "施設予約のデフォルト教室"
        },
        "holiday_group_id": {
          "type": "text",
          "module": "holiday",
          "nullable": true,
          "description": "休日管理の対象グループ ID"
        }
      }
    }
  }
})node";
}
