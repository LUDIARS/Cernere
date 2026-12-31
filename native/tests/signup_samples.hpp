// Domain: signup-fields
// Node 版で作った値。Node 版は消したので、直すときはここを直す。
#pragma once
inline constexpr char signup_samples[] = R"signup({
  "definition": {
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
        "member_type": {
          "type": "text",
          "module": "profile"
        },
        "name": {
          "type": "text",
          "module": "profile"
        },
        "nickname": {
          "type": "text",
          "module": "profile"
        },
        "role_title": {
          "type": "text",
          "module": "profile"
        },
        "department_name": {
          "type": "text",
          "module": "profile"
        },
        "grade": {
          "type": "integer",
          "module": "profile"
        },
        "company": {
          "type": "text",
          "module": "profile"
        }
      }
    }
  },
  "seen": {
    "version": 2,
    "columns": [
      "name",
      "role_title",
      "department_name"
    ]
  },
  "fields": [
    {
      "project": null,
      "column": "member_type",
      "label": "在校生／OB",
      "required": true,
      "input": "tabs",
      "columnType": "text",
      "maxLength": null,
      "placeholder": null,
      "help": null,
      "options": [
        {
          "value": "student",
          "label": "在校生"
        },
        {
          "value": "alumni",
          "label": "OB"
        }
      ],
      "visibleTo": null,
      "sharedWith": null,
      "value": null,
      "filled": false
    },
    {
      "project": null,
      "column": "name",
      "label": "名前",
      "required": true,
      "input": "text",
      "columnType": "text",
      "maxLength": 200,
      "placeholder": null,
      "help": null,
      "options": null,
      "visibleTo": null,
      "sharedWith": null,
      "value": null,
      "filled": false
    },
    {
      "project": null,
      "column": "nickname",
      "label": "ニックネーム",
      "required": false,
      "input": "text",
      "columnType": "text",
      "maxLength": 200,
      "placeholder": null,
      "help": null,
      "options": null,
      "visibleTo": null,
      "sharedWith": null,
      "value": null,
      "filled": false
    },
    {
      "project": null,
      "column": "role_title",
      "label": "役職",
      "required": true,
      "input": "text",
      "columnType": "text",
      "maxLength": 200,
      "placeholder": null,
      "help": null,
      "options": null,
      "visibleTo": null,
      "sharedWith": null,
      "value": null,
      "filled": false
    },
    {
      "project": null,
      "column": "department_name",
      "label": "学科",
      "required": true,
      "visibleWhen": {
        "column": "member_type",
        "value": "student"
      },
      "input": "text",
      "columnType": "text",
      "maxLength": 200,
      "placeholder": null,
      "help": null,
      "options": null,
      "visibleTo": null,
      "sharedWith": null,
      "value": null,
      "filled": false
    },
    {
      "project": null,
      "column": "grade",
      "label": "学年",
      "required": true,
      "visibleWhen": {
        "column": "member_type",
        "value": "student"
      },
      "minimum": 1,
      "input": "number",
      "columnType": "integer",
      "maxLength": null,
      "placeholder": null,
      "help": null,
      "options": null,
      "visibleTo": null,
      "sharedWith": null,
      "value": null,
      "filled": false
    },
    {
      "project": null,
      "column": "company",
      "label": "会社",
      "required": false,
      "visibleWhen": {
        "column": "member_type",
        "value": "alumni"
      },
      "input": "text",
      "columnType": "text",
      "maxLength": 200,
      "placeholder": null,
      "help": null,
      "options": null,
      "visibleTo": null,
      "sharedWith": null,
      "value": null,
      "filled": false
    }
  ],
  "missing": [
    "member_type",
    "name",
    "role_title"
  ],
  "optional": [
    "nickname"
  ],
  "records": [
    {
      "input": {},
      "output": {
        "ok": false,
        "errors": {
          "member_type": "入力してください",
          "name": "入力してください",
          "role_title": "入力してください"
        }
      }
    },
    {
      "input": {
        "member_type": "student",
        "name": " N ",
        "role_title": "M"
      },
      "output": {
        "ok": false,
        "errors": {
          "department_name": "入力してください",
          "grade": "入力してください"
        }
      }
    },
    {
      "input": {
        "member_type": "student",
        "name": " N ",
        "role_title": "M",
        "department_name": "Games",
        "grade": " 2 ",
        "company": "hidden"
      },
      "output": {
        "ok": true,
        "values": {
          "member_type": "student",
          "name": "N",
          "role_title": "M",
          "department_name": "Games",
          "grade": 2
        }
      }
    },
    {
      "input": {
        "member_type": "alumni",
        "name": "A",
        "role_title": "M",
        "grade": "hidden"
      },
      "output": {
        "ok": true,
        "values": {
          "member_type": "alumni",
          "name": "A",
          "role_title": "M"
        }
      }
    },
    {
      "input": {
        "member_type": "student",
        "name": "   ",
        "grade": "0"
      },
      "output": {
        "ok": false,
        "errors": {
          "name": "入力してください",
          "role_title": "入力してください",
          "department_name": "入力してください",
          "grade": "1 以上で入力してください"
        }
      }
    },
    {
      "input": {
        "member_type": "student",
        "grade": 2147483648
      },
      "output": {
        "ok": false,
        "errors": {
          "name": "入力してください",
          "role_title": "入力してください",
          "department_name": "入力してください",
          "grade": "大きすぎる数です"
        }
      }
    },
    {
      "input": {
        "member_type": "student",
        "grade": "1.2"
      },
      "output": {
        "ok": false,
        "errors": {
          "name": "入力してください",
          "role_title": "入力してください",
          "department_name": "入力してください",
          "grade": "整数で入力してください"
        }
      }
    },
    {
      "input": {
        "member_type": "other",
        "role_title": 5
      },
      "output": {
        "ok": false,
        "errors": {
          "member_type": "選択肢から選んでください",
          "name": "入力してください",
          "role_title": "文字で入力してください"
        }
      }
    }
  ]
})signup";
