FROM golang:1.25-alpine AS build
WORKDIR /src
COPY go.mod main.go main_test.go ./
COPY estimate ./estimate
ENV CGO_ENABLED=0
RUN go test ./... && go build -trimpath -o /flow .

FROM scratch
COPY --from=build /flow /flow
USER 65532:65532
EXPOSE 8081
HEALTHCHECK --interval=5s --timeout=3s --retries=6 CMD ["/flow", "-health"]
ENTRYPOINT ["/flow"]
