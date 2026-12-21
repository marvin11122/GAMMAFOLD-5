;;;; GammaFold 5 — Common Lisp orchestrator (SBCL + SB-ALIEN)
;;;;
;;;; Loads build/libgammafold.so (the C + x86-64 assembly core) and drives the
;;;; agent registry, prompt synthesis, deterministic routing and the 5-stage
;;;; team pipeline. The prompt text is assembled in Lisp from FFI metadata and
;;;; cross-checked byte-for-byte against the C formatter in tests/run_tests.sh.

(defun library-path ()
  (or (sb-ext:posix-getenv "GF5_LIBRARY")
      (let* ((source (or *load-truename* #P"lisp/orchestrator.lisp"))
             (dir (make-pathname :name nil :type nil :defaults source)))
        (namestring (merge-pathnames #P"../build/libgammafold.so" dir)))))

(sb-alien:load-shared-object (library-path))

;; --- FFI bindings ----------------------------------------------------------
(define-alien-routine ("gf5_version" gf5-version) c-string)
(define-alien-routine ("gf5_agent_count" gf5-agent-count) unsigned-int)
(define-alien-routine ("gf5_team_stage_count" gf5-team-stage-count) unsigned-int)

(define-alien-routine ("gf5_agent_id" gf5-agent-id) c-string
  (index unsigned-int))
(define-alien-routine ("gf5_agent_name" gf5-agent-name) c-string
  (index unsigned-int))
(define-alien-routine ("gf5_agent_role" gf5-agent-role) c-string
  (index unsigned-int))
(define-alien-routine ("gf5_agent_color" gf5-agent-color) c-string
  (index unsigned-int))
(define-alien-routine ("gf5_agent_instruction" gf5-agent-instruction) c-string
  (index unsigned-int))
(define-alien-routine ("gf5_team_stage" gf5-team-stage) c-string
  (index unsigned-int))

(define-alien-routine ("gf5_fnv1a64_str" gf5-fnv1a64-str) (unsigned 64)
  (prompt c-string))
(define-alien-routine ("gf5_hash_prompt" gf5-hash-prompt) (unsigned 64)
  (prompt c-string))
(define-alien-routine ("gf5_route_index" gf5-route-index) unsigned-int
  (prompt c-string))

(define-alien-routine ("gf5_llm_ask_buf" gf5-llm-ask-buf) int
  (url c-string)
  (model c-string)
  (agent c-string)
  (prompt c-string)
  (team int)
  (verbose int)
  (max-tokens int)
  (temperature double)
  (raw int)
  (out (* (sb-alien:unsigned 8)))
  (out-size unsigned-long)
  (out-len (* (sb-alien:unsigned 64)))
  (err (* (sb-alien:unsigned 8)))
  (err-size unsigned-long))

(define-alien-routine ("gf5_run_buf" gf5-run-buf) int
  (provider c-string)
  (run-id c-string)
  (run-dir c-string)
  (request c-string)
  (url c-string)
  (model c-string)
  (max-tokens int)
  (temperature double)
  (resume int)
  (retries int)
  (verbose int)
  (out (* (sb-alien:unsigned 8)))
  (out-size unsigned-long)
  (out-len (* (sb-alien:unsigned 64)))
  (err (* (sb-alien:unsigned 8)))
  (err-size unsigned-long))

;; --- Registry helpers ------------------------------------------------------
(defun agent-at (index)
  (list :index index
        :id (gf5-agent-id index)
        :name (gf5-agent-name index)
        :role (gf5-agent-role index)
        :color (gf5-agent-color index)
        :instruction (gf5-agent-instruction index)))

(defun find-agent (id)
  (or (loop for i below (gf5-agent-count)
            for agent = (agent-at i)
            when (string= (getf agent :id) id)
              return agent)
      (agent-at 0)))

;; --- Prompt synthesis (must stay byte-identical to c/team_ai.c) ------------
(defparameter *json-schema*
  (concatenate 'string
               "JSON SCHEMA:" (string #\Newline)
               "{" (string #\Newline)
               "  \"explanation\": \"string (markdown)\"," (string #\Newline)
               "  \"files\": [" (string #\Newline)
               "    { \"name\": \"string\", \"content\": \"string\", \"language\": \"string\" }" (string #\Newline)
               "  ]" (string #\Newline)
               "}" (string #\Newline)))

(defun build-system-prompt (agent-id team-mode verbose)
  (let ((agent (find-agent agent-id)))
    (with-output-to-string (s)
      (if team-mode
          (progn
            (format s "You are the \"GammaFold 5\", an elite autonomous development team working in unison inside a single model.~%~%")
            (format s "THE TEAM ROLES (Internal Simulation):~%")
            (format s "1. [PRODUCT OWNER]: Analyzing user requirements.~%")
            (format s "2. [ARCHITECT]: Determining structure (Tailwind, Lucide, React/Vanilla).~%")
            (format s "3. [DESIGNER]: Enforcing \"Google Gamma Glass\" aesthetic (Neon Blue/Red/Yellow/Green, Dark Mode, Glassmorphism).~%")
            (format s "4. [DEVELOPER]: Writing the code.~%")
            (format s "5. [QA SPECIALIST]: Verifying JSON validity and file completeness.~%~%")
            (format s "GOAL: Synthesize the combined output into a SINGLE JSON response.~%~%")
            (format s "STRICT OUTPUT RULES:~%")
            (format s "1. Generate a COMPLETE, runnable web project.~%")
            (format s "2. Start with 'index.html'.~%")
            (format s "3. Use Tailwind CSS via CDN.~%")
            (format s "4. OUTPUT FORMAT: JSON ONLY. No markdown code fences around the JSON.~%~%")
            (write-string *json-schema* s)
            (when verbose
              (format s "5. Provide a detailed explanation of architectural choices.~%")))
          (progn
            (format s "You are VibeCode, elite AI. Persona: ~A (~A).~%~A~%~%"
                    (getf agent :name)
                    (getf agent :role)
                    (getf agent :instruction))
            (format s "STRICT OUTPUT RULES:~%")
            (format s "1. Generate a COMPLETE, runnable web project.~%")
            (format s "2. Start with 'index.html'.~%")
            (format s "3. Use Tailwind CSS via CDN.~%")
            (format s "4. OUTPUT FORMAT: JSON ONLY. No markdown code fences around the JSON.~%~%")
            (write-string *json-schema* s))))))

;; --- Formatting helpers ----------------------------------------------------
(defun hex64 (n)
  (string-downcase (format nil "~16,'0X" n)))

(defun join-args (args)
  (format nil "~{~A~^ ~}" args))

(defun write-hash-report (prompt)
  (let* ((raw (gf5-fnv1a64-str prompt))
         (mixed (gf5-hash-prompt prompt))
         (route (mod mixed (gf5-agent-count)))
         (agent (agent-at route)))
    (format t "fnv1a64=0x~A mix64=0x~A route_index=~D route_id=~A~%"
            (hex64 raw) (hex64 mixed) route (getf agent :id))))

(defun write-route (prompt)
  (let* ((mixed (gf5-hash-prompt prompt))
         (route (mod mixed (gf5-agent-count)))
         (agent (agent-at route)))
    (format t "route_index=~D route_id=~A hash=0x~A prompt=~A~%"
            route (getf agent :id) (hex64 mixed) prompt)))

;; --- 5-stage team pipeline -------------------------------------------------
;; Product Owner -> Architect, Architect -> Architect, Designer -> Gamma Artist,
;; Developer -> Engineer, QA Specialist -> Zen Master.
(defparameter *stage-owner* #(0 0 1 2 3))

(defun write-pipeline (prompt)
  (let* ((mixed (gf5-hash-prompt prompt))
         (route (mod mixed (gf5-agent-count)))
         (routed (agent-at route)))
    (format t "route: ~A (~A)~%" (getf routed :id) (getf routed :name))
    (dotimes (i (gf5-team-stage-count))
      (let ((owner (agent-at (aref *stage-owner* i))))
        (format t "[~D/~D] ~A -> ~A [~A]~%"
                (1+ i)
                (gf5-team-stage-count)
                (gf5-team-stage i)
                (getf owner :name)
                (getf owner :id))))))

;; --- llama.cpp bridge (port 8080 by default) -------------------------------
(defun alien-chars->utf8-string (buf len)
  (let ((octets (make-array len :element-type '(unsigned-byte 8))))
    (dotimes (i len octets)
      (setf (aref octets i) (sb-alien:deref buf i)))
    (sb-ext:octets-to-string octets :external-format :utf-8)))

(defun alien-cstr->string (buf limit)
  (let ((len 0))
    (loop while (and (< len limit) (/= 0 (sb-alien:deref buf len)))
          do (incf len))
    (alien-chars->utf8-string buf len)))

(defun gf5-ask (url model agent prompt team verbose max-tokens temperature raw)
  (let* ((out-size 1048576)
         (err-size 1024)
         (outbuf (sb-alien:make-alien (sb-alien:unsigned 8) out-size))
         (errbuf (sb-alien:make-alien (sb-alien:unsigned 8) err-size))
         (outlen (sb-alien:make-alien (sb-alien:unsigned 64) 1)))
    (unwind-protect
         (progn
           (setf (sb-alien:deref outlen 0) 0)
           (setf (sb-alien:deref errbuf 0) 0)
           (let ((rc (gf5-llm-ask-buf url model agent prompt
                                      (if team 1 0)
                                      (if verbose 1 0)
                                      max-tokens
                                      temperature
                                      (if raw 1 0)
                                      outbuf out-size outlen errbuf err-size)))
             (if (/= rc 0)
                 (values nil (alien-cstr->string errbuf err-size))
                 (values (alien-chars->utf8-string outbuf
                                                   (sb-alien:deref outlen 0))
                         nil))))
      (sb-alien:free-alien outbuf)
      (sb-alien:free-alien errbuf)
      (sb-alien:free-alien outlen))))

(defmacro take-option-value (list-var flag)
  `(if ,list-var
       (pop ,list-var)
       (progn
         (format *error-output* "gammafold5(lisp): ~A requires a value~%" ,flag)
         (sb-ext:exit :code 2))))

(defun parse-positive-int (s flag)
  (handler-case
      (let ((v (parse-integer s)))
        (if (<= 1 v 1000000)
            v
            (error "out of range")))
    (error ()
      (format *error-output* "gammafold5(lisp): invalid ~A ~A~%" flag s)
      (sb-ext:exit :code 2))))

(defun parse-temperature (s)
  (handler-case
      (let ((v (let ((*read-eval* nil)) (read-from-string s))))
        (if (and (realp v) (<= 0 v 5))
            (float v 1.0d0)
            (error "out of range")))
    (error ()
      (format *error-output* "gammafold5(lisp): invalid --temperature ~A~%" s)
      (sb-ext:exit :code 2))))

(defun parse-ask-args (args)
  (let ((team nil)
        (verbose nil)
        (raw nil)
        (agent "architect")
        (url (or (sb-ext:posix-getenv "GF5_LLM_URL") "http://127.0.0.1:8080"))
        (model (or (sb-ext:posix-getenv "GF5_LLM_MODEL") "gemma4-beast"))
        (max-tokens 512)
        (temperature 0.7d0)
        (rest args))
    (loop while (and rest (>= (length (first rest)) 2)
                     (string= "--" (subseq (first rest) 0 2)))
          do (let ((a (pop rest)))
               (cond
                 ((string= a "--team") (setf team t))
                 ((string= a "--verbose") (setf verbose t))
                 ((string= a "--raw") (setf raw t))
                 ((string= a "--agent") (setf agent (take-option-value rest a)))
                 ((string= a "--url") (setf url (take-option-value rest a)))
                 ((string= a "--model") (setf model (take-option-value rest a)))
                 ((string= a "--max-tokens")
                  (setf max-tokens (parse-positive-int (take-option-value rest a) a)))
                 ((string= a "--temperature")
                  (setf temperature (parse-temperature (take-option-value rest a))))
                 (t
                  (format *error-output* "gammafold5(lisp): unknown option ~A~%" a)
                  (sb-ext:exit :code 2)))))
    (when (null rest)
      (format *error-output* "gammafold5(lisp): ask requires a prompt~%")
      (sb-ext:exit :code 2))
    (values url model agent (join-args rest) team verbose max-tokens temperature raw)))

(defun cmd-ask (args)
  (multiple-value-bind (url model agent prompt team verbose max-tokens temperature raw)
      (parse-ask-args args)
    (multiple-value-bind (text err)
        (gf5-ask url model agent prompt team verbose max-tokens temperature raw)
      (if err
          (progn
            (format *error-output* "gammafold5(lisp): llama.cpp error: ~A~%" err)
            (sb-ext:exit :code 1))
          (progn
            (write-string text)
            (unless (and (> (length text) 0)
                         (char= (char text (1- (length text))) #\Newline))
              (terpri)))))))

;; --- Staged native run via FFI (Phase 2) -----------------------------------
(defun gf5-run (provider run-id run-dir request url model
                max-tokens temperature resume retries verbose)
  (let* ((out-size 1048576)
         (err-size 1024)
         (outbuf (sb-alien:make-alien (sb-alien:unsigned 8) out-size))
         (errbuf (sb-alien:make-alien (sb-alien:unsigned 8) err-size))
         (outlen (sb-alien:make-alien (sb-alien:unsigned 64) 1)))
    (unwind-protect
         (progn
           (setf (sb-alien:deref outlen 0) 0)
           (setf (sb-alien:deref errbuf 0) 0)
           (let ((rc (gf5-run-buf provider run-id run-dir request url model
                                  max-tokens temperature
                                  (if resume 1 0) retries
                                  (if verbose 1 0)
                                  outbuf out-size outlen errbuf err-size)))
             (if (/= rc 0)
                 (values (alien-chars->utf8-string outbuf
                                                   (sb-alien:deref outlen 0))
                         (alien-cstr->string errbuf err-size))
                 (values (alien-chars->utf8-string outbuf
                                                   (sb-alien:deref outlen 0))
                         nil))))
      (sb-alien:free-alien outbuf)
      (sb-alien:free-alien errbuf)
      (sb-alien:free-alien outlen))))

(defun parse-run-args (args)
  (let ((provider "mock")
        (run-dir (or (sb-ext:posix-getenv "GF5_RUN_DIR") "runs"))
        (run-id nil)
        (resume nil)
        (verbose nil)
        (url (or (sb-ext:posix-getenv "GF5_LLM_URL") "http://127.0.0.1:8080"))
        (model (or (sb-ext:posix-getenv "GF5_LLM_MODEL") "gemma4-beast"))
        (max-tokens 2048)
        (temperature 0.2d0)
        (retries 1)
        (rest args))
    (loop while (and rest
                     (>= (length rest) 2)
                     (string= "--" (subseq (first rest) 0 2)))
          do (let ((a (pop rest)))
               (cond
                 ((string= a "--") (return))
                 ((string= a "--provider")
                  (setf provider (take-option-value rest a)))
                 ((string= a "--run-dir")
                  (setf run-dir (take-option-value rest a)))
                 ((string= a "--run-id")
                  (setf run-id (take-option-value rest a)))
                 ((string= a "--resume") (setf resume t))
                 ((string= a "--verbose") (setf verbose t))
                 ((string= a "--url")
                  (setf url (take-option-value rest a)))
                 ((string= a "--model")
                  (setf model (take-option-value rest a)))
                 ((string= a "--max-tokens")
                  (setf max-tokens (parse-positive-int (take-option-value rest a) a)))
                 ((string= a "--retries")
                  (let ((s (take-option-value rest a)))
                    (handler-case
                        (let ((v (parse-integer s)))
                          (if (<= 0 v 8)
                              (setf retries v)
                              (error "range")))
                      (error ()
                        (format *error-output*
                                "gammafold5(lisp): invalid --retries ~A (0..8)~%" s)
                        (sb-ext:exit :code 2)))))
                 ((string= a "--temperature")
                  (setf temperature (parse-temperature (take-option-value rest a))))
                 (t
                  (format *error-output* "gammafold5(lisp): unknown option ~A~%" a)
                  (sb-ext:exit :code 2)))))
    (when (null rest)
      (format *error-output* "gammafold5(lisp): run requires a request~%")
      (sb-ext:exit :code 2))
    (let ((request (join-args rest)))
      (unless run-id
        (setf run-id (format nil "run-~A" (hex64 (gf5-hash-prompt request)))))
      (values provider run-id run-dir request url model
              max-tokens temperature resume retries verbose))))

(defun cmd-run (args)
  (multiple-value-bind (provider run-id run-dir request url model
                        max-tokens temperature resume retries verbose)
      (parse-run-args args)
    (multiple-value-bind (report err)
        (gf5-run provider run-id run-dir request url model
                 max-tokens temperature resume retries verbose)
      (when (and report (> (length report) 0))
        (write-string report))
      (if err
          (progn
            (format *error-output* "gammafold5(lisp): run error: ~A~%" err)
            (sb-ext:exit :code 1))
          t))))

;; --- CLI -------------------------------------------------------------------
(defun usage ()
  (format t "gammafold5(lisp) ~A — Common Lisp orchestrator over libgammafold.so~%~%" (gf5-version))
  (format t "Usage:~%")
  (format t "  sbcl --script lisp/orchestrator.lisp version~%")
  (format t "  sbcl --script lisp/orchestrator.lisp list~%")
  (format t "  sbcl --script lisp/orchestrator.lisp stages~%")
  (format t "  sbcl --script lisp/orchestrator.lisp route <prompt...>~%")
  (format t "  sbcl --script lisp/orchestrator.lisp hash <prompt...>~%")
  (format t "  sbcl --script lisp/orchestrator.lisp pipeline <prompt...>~%")
  (format t "  sbcl --script lisp/orchestrator.lisp prompt [--team] [--verbose] <agent-id>~%")
  (format t "  sbcl --script lisp/orchestrator.lisp team [--verbose]~%")
  (format t "  sbcl --script lisp/orchestrator.lisp ask [--team] [--verbose] [--raw]~%")
  (format t "                 [--agent ID] [--url URL] [--model M] [--max-tokens N]~%")
  (format t "                 [--temperature T] <prompt...>~%")
  (format t "  sbcl --script lisp/orchestrator.lisp run [--provider mock|llama]~%")
  (format t "                 [--run-dir DIR] [--run-id ID] [--resume] [--retries N]~%")
  (format t "                 [--url URL] [--model M] [--max-tokens N]~%")
  (format t "                 [--temperature T] [--verbose] <request...>~%"))

(defun parse-agent-flags (args)
  (let ((team nil)
        (verbose nil)
        (agent nil)
        (bad nil))
    (dolist (arg args)
      (cond
        ((string= arg "--team") (setf team t))
        ((string= arg "--verbose") (setf verbose t))
        ((and (>= (length arg) 1) (char= (char arg 0) #\-))
         (format *error-output* "gammafold5(lisp): unknown option ~A~%" arg)
         (setf bad t))
        ((null agent) (setf agent arg))
        (t
         (format *error-output* "gammafold5(lisp): unexpected argument ~A~%" arg)
         (setf bad t))))
    (if bad
        (sb-ext:exit :code 2)
        (values (or agent "architect") team verbose))))

(defun cmd-team (args)
  (let ((verbose nil))
    (dolist (arg args)
      (if (string= arg "--verbose")
          (setf verbose t)
          (progn
            (format *error-output* "gammafold5(lisp): unknown option ~A~%" arg)
            (sb-ext:exit :code 2))))
    (write-string (build-system-prompt "architect" t verbose))))

(defun cmd-selftest ()
  (let ((ok t)
        (team-prompt (build-system-prompt "architect" t nil))
        (single-prompt (build-system-prompt "designer" nil nil)))
    (macrolet ((check (form name)
                 `(unless ,form
                    (format *error-output* "selftest(lisp) FAIL: ~A~%" ,name)
                    (setf ok nil))))
      (check (= (gf5-agent-count) 4) "agent count")
      (check (= (gf5-team-stage-count) 5) "stage count")
      (check (string= (gf5-agent-id 0) "architect") "agent 0")
      (check (string= (gf5-agent-id 3) "minimalist") "agent 3")
      (check (= (gf5-fnv1a64-str "hello") #xa430d84680aabd0b) "fnv hello")
      (check (= (gf5-hash-prompt "hello") #x16fe05a1c75bcd0f) "mix hello")
      (check (= (gf5-route-index "hello") 3) "route hello index")
      (check (string= (getf (agent-at (gf5-route-index "hello")) :id) "minimalist")
             "route hello id")
      (check (not (null (search "\"GammaFold 5\"" team-prompt))) "team prompt name")
      (check (not (null (search "[PRODUCT OWNER]" team-prompt))) "team product owner")
      (check (not (null (search "[QA SPECIALIST]" team-prompt))) "team qa")
      (check (not (null (search "Persona: Gamma Artist (Visuals & Motion)"
                               single-prompt)))
             "single prompt persona"))
    (when ok
      (format t "selftest(lisp): all checks passed~%"))))

(defun main ()
  (let* ((args (rest sb-ext:*posix-argv*))
         (cmd (first args))
         (rest (rest args)))
    (cond
      ((or (null cmd) (string= cmd "help") (string= cmd "--help") (string= cmd "-h"))
       (usage))
      ((string= cmd "version")
       (format t "gammafold5 ~A~%" (gf5-version)))
      ((string= cmd "list")
       (dotimes (i (gf5-agent-count))
         (let ((a (agent-at i)))
           (format t "~D ~A ~A | ~A | ~A~%"
                   i (getf a :id) (getf a :name) (getf a :role) (getf a :color)))))
      ((string= cmd "stages")
       (dotimes (i (gf5-team-stage-count))
         (format t "~D ~A~%" (1+ i) (gf5-team-stage i))))
      ((string= cmd "hash")
       (write-hash-report (join-args rest)))
      ((string= cmd "route")
       (write-route (join-args rest)))
      ((string= cmd "pipeline")
       (write-pipeline (join-args rest)))
      ((string= cmd "prompt")
       (multiple-value-bind (agent team verbose) (parse-agent-flags rest)
         (write-string (build-system-prompt agent team verbose))))
      ((string= cmd "team")
       (cmd-team rest))
      ((string= cmd "ask")
       (cmd-ask rest))
      ((string= cmd "run")
       (cmd-run rest))
      ((string= cmd "selftest")
       (cmd-selftest))
      (t
       (format *error-output* "gammafold5(lisp): unknown command ~A~%" cmd)
       (usage)
       (sb-ext:exit :code 2)))
    (sb-ext:exit :code 0)))

(main)
