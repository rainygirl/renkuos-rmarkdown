<img src="icon.png" width="64" align="left" alt="">

# R Markdown for Haiku OS

[English](README.md)

마크다운 문법을 그대로 두고 스타일만 입히는 편집기입니다. 문법 문자를 숨기거나 바꾸지 않고 흐리게만 표시하며, 그 문자가 꾸미는 대상에 스타일을 적용합니다. 제목은 제목처럼 보이고 **굵게**는 굵게 보이지만, 디스크에 저장되는 파일은 입력한 그대로이고 캐럿이 모든 문자에 닿습니다.

![다크 모드로 연 편집기](screenshots/window.png)

## 요구 사항

Haiku OS (x86 또는 x86_64). 크로스 컴파일러가 필요 없으니 실행할 기기에서 그대로 빌드하시면 됩니다.

arm64에서도 빌드되어 동작합니다. Haiku 키트만 사용하므로 그 밖의 의존성이 없어 크로스 컴파일로 만들었습니다.

## 설치

### 패키지 저장소에서

32비트 x86과 arm64용 패키지를 [pkgman.rainygirl.com](https://pkgman.rainygirl.com)에서 배포합니다. 아키텍처에 맞는 저장소를 추가한 뒤 설치하시면 됩니다.

```sh
pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2   # 32비트 x86
pkgman add-repo https://pkgman.rainygirl.com/arm64      # arm64
pkgman install rmarkdown
```

### 소스에서

```sh
./install.sh
```

컴파일한 뒤 바이너리를 `~/config/non-packaged/apps/`에 넣고, **Deskbar → Applications** 메뉴와 **바탕화면** 양쪽에 링크를 만듭니다.

```sh
./install.sh --build-only   # 빌드만 하고 설치하지 않음
./install.sh --uninstall    # 제거
```

또는 명령 한 줄로 설치할 수도 있습니다. 아키텍처에 맞는 저장소를 알아서 고릅니다([설명](https://github.com/rainygirl/renkuos-rappmarket/blob/main/README.ko.md)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rmarkdown
```

## 사용법

**파일 → 열기**로 열거나, 명령줄에 파일을 넘기면 됩니다.

```sh
"R Markdown" notes.md
```

스타일이 적용되는 문법: 제목(`#`과 밑줄 방식), 굵게, 기울임, 굵은 기울임, 인라인 코드, 코드 블록, 인용, 글머리·번호·할 일 목록, 링크, 이미지, 구분선, GitHub 표.

- **표**는 고정폭 글꼴로 표시하고 `|`와 `|---|` 줄은 흐리게 표시합니다. 열을 맞춰 입력한 표는 그대로 맞춰 보입니다.
- **이미지 링크**는 그 줄 오른쪽 띠에 썸네일과 이미지 크기(없으면 "찾을 수 없음")를 보여 줍니다. 본문 텍스트는 건드리지 않습니다. 이미지는 별도 스레드에서 Translation Kit으로 읽으므로 큰 사진이 있어도 입력이 멈추지 않습니다. 상대 경로는 문서가 있는 폴더를 기준으로 하며, 웹 이미지는 내려받지 않습니다.

| 메뉴 | |
|---|---|
| **파일 → HTML로 내보내기...** | `Alt+E`. 스타일시트(라이트·다크)를 안에 담은 UTF-8 `.html` 파일 하나로 저장합니다. 어느 폴더에 저장해도 상대 경로 이미지가 그대로 보입니다 |
| **파일 → HTML에 이미지 포함** | 로컬 이미지를 `data:` URI로 페이지 안에 넣어, 파일 하나만 보내면 되게 합니다. 다음 실행에도 유지됩니다 |
| **파일 → PDF로 내보내기...** | `Shift+Alt+E`. 글꼴과 이미지를 안에 담은 A4 PDF로 저장합니다. 아래 [PDF](#pdf)를 보세요 |
| **보기 → 글자 크게 / 작게** | `Alt+plus` / `Alt+minus`, 다음 실행에도 유지됩니다 |
| **보기 → 다크 모드** | `Alt+D`. 처음에는 데스크톱 테마를 따르고 이후 선택을 기억합니다 |
| **보기 → 미리 보기** | `Alt+P`. 목록, 인용, 열을 맞춘 표, 이미지, 구분선을 렌더링한 읽기 전용 창입니다. 입력을 멈추면 곧 편집기를 따라 갱신되고 스크롤도 함께 움직입니다 |
| **보기 → 브라우저에서 미리 보기** | `Shift+Alt+P`. 임시 폴더에 페이지를 저장해 웹 브라우저로 엽니다 |
| **언어** | 한국어·영어. 처음에는 시스템 언어를 따릅니다 |

한글을 비롯한 입력기 입력이 정상 동작합니다.

### 내보내기가 지원하는 문법

CommonMark와 GitHub의 표·할 일 목록을 지원합니다. 제목, 강조, 인라인 코드와 코드 블록(펜스·들여쓰기), 중첩·느슨한 목록, 인용, 링크, 자동 링크, 이미지, 구분선, 강제 줄바꿈, 자주 쓰는 `&엔티티;`. `**강조.**뒤`처럼 한국어·일본어·중국어 글자에 붙은 강조도 CommonMark와 달리 굵게 처리합니다. 문서 안의 HTML 태그는 페이지에 넣지 않고 글자로 보여 주며, `javascript:` 링크는 지웁니다. 참조 방식 링크(`[글][ref]`)와 각주는 지원하지 않습니다.

### PDF

**파일 → PDF로 내보내기...**는 문서를 A4 쪽(여백 20mm, 아래쪽에 쪽 번호)으로 짜서, 다른 것 없이 그대로 읽히는 PDF로 저장합니다. 제목, 문단, 중첩·번호 목록, 할 일 목록, 인용, 코드 블록, 표(쪽이 넘어가면 머리 행을 다시 찍습니다), 구분선, 로컬 이미지, 누를 수 있는 링크가 들어갑니다. 편집기가 다크 모드여도 PDF는 늘 밝은 바탕입니다.

- **진짜 글자.** 본문은 시스템의 기본 글꼴과 고정폭 글꼴로 짜고, 그 글꼴에 없는 한글·가나 같은 글자는 시스템에서 그 글자를 가진 글꼴(기본 설치에서는 Noto Sans CJK)에서 가져옵니다. 글꼴은 문서에 쓰인 글리프만 남겨 글꼴 그대로 넣으므로 PDF가 작고, 글자는 PDF 뷰어의 글꼴 엔진이 그립니다. TrueType과 CFF(OpenType `.otf`) 글꼴은 그대로 넣고, 기본 설치의 Noto Sans CJK 같은 CFF2 가변 글꼴은 화면에 보이는 굵기(Regular, Bold)로 넣되, 획이 겹쳐 있어 CFF로는 제대로 그리지 못하는 뷰어가 있으므로 TrueType 윤곽선으로 바꿔 넣습니다. 그렇게 넣을 수 없는 것(가변 TrueType 글꼴, app_server가 만들어 낸 굵은꼴·기울임꼴, 읽지 못하는 글꼴 파일)은 윤곽선으로 넣습니다. 어느 쪽이든 한국어·일본어를 포함해 글자를 선택하고 검색하고 복사할 수 있습니다.
- **책갈피.** 모든 제목이 수준별로 중첩된 책갈피가 되고, PDF를 열면 책갈피가 함께 보입니다.
- **링크.** 웹 링크는 브라우저에서 열립니다. `#앵커` 링크는 GitHub와 같은 규칙으로 만든 앵커의 제목으로 이동합니다: `[Install](#install)`, `[설치](#설치)`.

Haiku에는 PDF 라이브러리가 없고, RenkuOS에는 인쇄해 넣을 "PDF Writer" 프린터 드라이버도 들어 있지 않습니다(프린터 애드온은 PostScript, PCL, LIPS, Gutenprint, Preview뿐입니다). 그래서 R Markdown이 쪽을 직접 짜고, 라이브러리 없이 자체 PDF 작성기(`PdfWriter.cpp`, 글꼴은 `FontFile.cpp`와 `FontFileCff.cpp`)로 파일을 씁니다.

## 빌드

```sh
tests/run.sh                  # 변환기 테스트. C++ 컴파일러만 있으면 어디서든 실행됩니다
tools/cross-build.sh x86      # 로컬 RenkuOS 빌드 컨테이너에서 크로스 빌드
tools/make-hpkg.sh x86        # 그 결과로 패키지 만들기
```

변환기(`MarkdownHtml.cpp`), PDF 작성기(`PdfWriter.cpp`), 글꼴 읽기(`FontFile.cpp`, `FontFileCff.cpp`)는 Haiku 키트를 쓰지 않는 순수 C++98이라 어디서나 테스트할 수 있습니다. `tools/cross-build.sh gcc2`로 32비트 Haiku의 gcc 2.95에서도 빌드되는지 확인합니다.

## 라이선스

MIT

## AI 사용 고지

R Markdown의 일부는 AI 코딩 도구(Anthropic Claude)의 도움을 받아 개발했습니다.
모든 코드는 작성자가 검토하고 테스트했습니다.
