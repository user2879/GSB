interface Props {
  image: string;
  folio: string;
}

export function ImagePane({ image, folio }: Props) {
  return (
    <div className="image-pane" data-testid="image-pane">
      <img src={image} alt={`manuscript folio ${folio}`} width={640} height={840} decoding="async" />
    </div>
  );
}
